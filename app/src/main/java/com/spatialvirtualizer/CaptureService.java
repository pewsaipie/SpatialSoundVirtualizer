package com.spatialvirtualizer;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ServiceInfo;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioPlaybackCaptureConfiguration;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Process;
import android.util.Log;

/** User-consented Android playback capture and real-time stereo pass-through/effect prototype. */
public final class CaptureService extends Service {
    public static final String ACTION_STATUS = "com.spatialvirtualizer.CAPTURE_STATUS";
    public static final String EXTRA_STATUS = "status";
    public static final String EXTRA_RESULT_CODE = "projection_result_code";
    public static final String EXTRA_RESULT_DATA = "projection_result_data";
    private static final String ACTION_STOP = "com.spatialvirtualizer.STOP_CAPTURE";
    private static final String CHANNEL_ID = "spatial_capture";
    private static final int NOTIFICATION_ID = 101;
    private static final int SAMPLE_RATE = 48000;
    private static final String TAG = "SpatialCapture";

    private volatile boolean running;
    private Thread audioThread;
    private AudioRecord recorder;
    private AudioTrack player;
    private MediaProjection projection;

    @Override public void onCreate() {
        super.onCreate();
        createNotificationChannel();
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_STOP.equals(intent.getAction())) {
            stopSelf();
            return START_NOT_STICKY;
        }
        if (running || projection != null) {
            announce("A capture session is already active.");
            return START_NOT_STICKY;
        }
        if (intent == null || !intent.hasExtra(EXTRA_RESULT_DATA)) {
            announce("Missing Android capture permission; session not started.");
            stopSelf();
            return START_NOT_STICKY;
        }

        try {
            startAsForeground();
            MediaProjectionManager manager = (MediaProjectionManager) getSystemService(Context.MEDIA_PROJECTION_SERVICE);
            int resultCode = intent.getIntExtra(EXTRA_RESULT_CODE, 0);
            Intent resultData = getIntentExtra(intent, EXTRA_RESULT_DATA);
            projection = manager.getMediaProjection(resultCode, resultData);
            if (projection == null) throw new IllegalStateException("Android did not provide a media projection.");
            projection.registerCallback(new MediaProjection.Callback() {
                @Override public void onStop() {
                    announce("Android capture permission ended.");
                    stopSelf();
                }
            }, new Handler(getMainLooper()));
            beginAudioPipeline();
        } catch (Exception e) {
            Log.e(TAG, "Unable to start capture", e);
            announce("Capture could not start: " + safeMessage(e));
            stopSelf();
        }
        return START_NOT_STICKY;
    }

    @SuppressWarnings("deprecation")
    private Intent getIntentExtra(Intent source, String key) {
        if (Build.VERSION.SDK_INT >= 33) return source.getParcelableExtra(key, Intent.class);
        return source.getParcelableExtra(key);
    }

    private void startAsForeground() {
        Notification notification = buildNotification();
        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION);
        } else {
            startForeground(NOTIFICATION_ID, notification);
        }
    }

    private void beginAudioPipeline() throws Exception {
        AudioPlaybackCaptureConfiguration config = new AudioPlaybackCaptureConfiguration.Builder(projection)
                .addMatchingUsage(AudioAttributes.USAGE_MEDIA)
                .addMatchingUsage(AudioAttributes.USAGE_GAME)
                .excludeUid(getApplicationInfo().uid)
                .build();
        AudioFormat format = new AudioFormat.Builder()
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setSampleRate(SAMPLE_RATE)
                .setChannelMask(AudioFormat.CHANNEL_IN_STEREO)
                .build();
        int minBytes = AudioRecord.getMinBufferSize(SAMPLE_RATE, AudioFormat.CHANNEL_IN_STEREO,
                AudioFormat.ENCODING_PCM_16BIT);
        if (minBytes <= 0) throw new IllegalStateException("Unsupported playback-capture audio format.");
        int bufferBytes = Math.max(minBytes * 2, 16 * 1024);
        recorder = new AudioRecord.Builder()
                .setAudioFormat(format)
                .setBufferSizeInBytes(bufferBytes)
                .setAudioPlaybackCaptureConfig(config)
                .build();
        if (recorder.getState() != AudioRecord.STATE_INITIALIZED) {
            throw new IllegalStateException("Playback capture could not initialize on this device.");
        }

        AudioAttributes outputAttributes = new AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                .setAllowedCapturePolicy(AudioAttributes.ALLOW_CAPTURE_BY_NONE)
                .build();
        AudioFormat outputFormat = new AudioFormat.Builder()
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setSampleRate(SAMPLE_RATE)
                .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                .build();
        int outputMinBytes = AudioTrack.getMinBufferSize(SAMPLE_RATE, AudioFormat.CHANNEL_OUT_STEREO,
                AudioFormat.ENCODING_PCM_16BIT);
        if (outputMinBytes <= 0) throw new IllegalStateException("Unsupported audio output format.");
        player = new AudioTrack.Builder()
                .setAudioAttributes(outputAttributes)
                .setAudioFormat(outputFormat)
                .setBufferSizeInBytes(Math.max(outputMinBytes * 2, 16 * 1024))
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build();
        if (player.getState() != AudioTrack.STATE_INITIALIZED) {
            throw new IllegalStateException("Audio output could not initialize.");
        }

        recorder.startRecording();
        player.play();
        running = true;
        audioThread = new Thread(this::runAudioLoop, "SpatialCaptureAudio");
        audioThread.start();
        announce("Capture active. Only Android-permitted media/game audio is processed; silence may mean the source blocks capture.");
    }

    private void runAudioLoop() {
        Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO);
        short[] block = new short[2048]; // 1024 stereo frames
        SharedPreferences prefs = getSharedPreferences("spatial", MODE_PRIVATE);
        try {
            while (running) {
                int read = recorder.read(block, 0, block.length, AudioRecord.READ_BLOCKING);
                if (read < 0) {
                    if (running) announce("Audio capture stopped by Android (code " + read + ").");
                    break;
                }
                if (read == 0) continue;
                int width = prefs.getInt("width", 35);
                StereoWidthProcessor.process(block, read, width);
                int written = 0;
                while (running && written < read) {
                    int count = player.write(block, written, read - written, AudioTrack.WRITE_BLOCKING);
                    if (count < 0) throw new IllegalStateException("Audio output write failed (" + count + ").");
                    if (count == 0) break;
                    written += count;
                }
            }
        } catch (Exception e) {
            if (running) {
                Log.e(TAG, "Audio pipeline failed", e);
                announce("Audio pipeline stopped: " + safeMessage(e));
            }
        } finally {
            stopSelf();
        }
    }

    @Override public void onDestroy() {
        running = false;
        if (recorder != null) {
            try { recorder.stop(); } catch (IllegalStateException ignored) { }
        }
        if (player != null) {
            try { player.pause(); player.flush(); player.stop(); } catch (IllegalStateException ignored) { }
        }
        if (audioThread != null && audioThread != Thread.currentThread()) {
            audioThread.interrupt();
            try { audioThread.join(300); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
        }
        if (recorder != null) { recorder.release(); recorder = null; }
        if (player != null) { player.release(); player = null; }
        if (projection != null) { projection.stop(); projection = null; }
        stopForeground(true);
        announce("Capture stopped.");
        super.onDestroy();
    }

    @Override public IBinder onBind(Intent intent) { return null; }

    private Notification buildNotification() {
        Intent stopIntent = new Intent(this, CaptureService.class).setAction(ACTION_STOP);
        int flags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= 23) flags |= PendingIntent.FLAG_IMMUTABLE;
        PendingIntent stop = PendingIntent.getService(this, 1, stopIntent, flags);
        Notification.Builder builder = Build.VERSION.SDK_INT >= 26
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);
        return builder.setSmallIcon(android.R.drawable.ic_lock_silent_mode_off)
                .setContentTitle("Spatial Sound is capturing audio")
                .setContentText("Android-permitted media audio · processed locally")
                .setOngoing(true)
                .addAction(android.R.drawable.ic_media_pause, "Stop", stop)
                .build();
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= 26) {
            NotificationChannel channel = new NotificationChannel(CHANNEL_ID,
                    "Spatial audio capture", NotificationManager.IMPORTANCE_LOW);
            channel.setDescription("Visible while user-approved audio capture is active");
            ((NotificationManager) getSystemService(NOTIFICATION_SERVICE)).createNotificationChannel(channel);
        }
    }

    private void announce(String message) {
        Intent state = new Intent(ACTION_STATUS).setPackage(getPackageName()).putExtra(EXTRA_STATUS, message);
        sendBroadcast(state);
    }

    private String safeMessage(Exception e) {
        String message = e.getMessage();
        return message == null ? e.getClass().getSimpleName() : message;
    }
}
