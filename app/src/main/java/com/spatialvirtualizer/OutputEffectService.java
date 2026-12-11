package com.spatialvirtualizer;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.media.audiofx.BassBoost;
import android.media.audiofx.Equalizer;
import android.media.audiofx.Virtualizer;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

/** Applies preset DSP directly to Android's output mix when the device permits the legacy API. */
public final class OutputEffectService extends Service {
    public static final String ACTION_STATUS = "com.spatialvirtualizer.EFFECT_STATUS";
    public static final String EXTRA_STATUS = "status";
    public static final String ACTION_APPLY = "com.spatialvirtualizer.APPLY_PRESET";
    public static final String EXTRA_PRESET = "preset";
    public static final String PRESET_MOVIE = "movie";
    public static final String PRESET_MUSIC = "music";
    public static final String PRESET_VOICE = "voice";
    public static final String PRESET_BASS = "bass";

    private static final String ACTION_STOP = "com.spatialvirtualizer.STOP_EFFECTS";
    private static final String CHANNEL_ID = "spatial_effects";
    private static final int NOTIFICATION_ID = 102;
    private static final String TAG = "OutputEffects";
    private static final int OUTPUT_MIX_SESSION = 0;
    private static final int[] PROFILE_FREQUENCIES = {60, 150, 400, 1000, 3000, 8000, 14000};

    private Equalizer equalizer;
    private BassBoost bassBoost;
    private Virtualizer virtualizer;
    private String activePreset = "";

    @Override public void onCreate() {
        super.onCreate();
        createNotificationChannel();
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_STOP.equals(intent.getAction())) {
            stopSelf();
            return START_NOT_STICKY;
        }
        String preset = intent == null ? null : intent.getStringExtra(EXTRA_PRESET);
        if (!ACTION_APPLY.equals(intent == null ? null : intent.getAction()) || preset == null) {
            announce("No preset selected.");
            stopSelf();
            return START_NOT_STICKY;
        }

        startAsForeground();
        try {
            ensureEffects();
            apply(preset);
            activePreset = preset;
            updateNotification("Sound preset: " + titleFor(preset));
            announce("Applied " + titleFor(preset) + " to the device output mix.");
        } catch (Exception e) {
            Log.e(TAG, "Output-mix effect unavailable", e);
            announce("This phone did not allow the system output effect: " + safeMessage(e));
            stopSelf();
        }
        return START_NOT_STICKY;
    }

    private void startAsForeground() {
        Notification notification = buildNotification("Starting sound preset");
        if (Build.VERSION.SDK_INT >= 34) {
            startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
        } else {
            startForeground(NOTIFICATION_ID, notification);
        }
    }

    private void ensureEffects() {
        if (equalizer == null) {
            // Session 0 is the legacy Android output-mix path. It avoids capturing and replaying audio.
            equalizer = new Equalizer(0, OUTPUT_MIX_SESSION);
            if (!equalizer.hasControl()) throw new IllegalStateException("Another effect owns the output mix.");
            equalizer.setEnabled(true);
        }
        if (bassBoost == null) {
            try {
                bassBoost = new BassBoost(0, OUTPUT_MIX_SESSION);
                if (!bassBoost.hasControl()) {
                    bassBoost.release();
                    bassBoost = null;
                }
            } catch (RuntimeException e) {
                Log.i(TAG, "Global bass boost unavailable", e);
                bassBoost = null;
            }
        }
        if (virtualizer == null) {
            try {
                virtualizer = new Virtualizer(0, OUTPUT_MIX_SESSION);
                if (!virtualizer.hasControl()) {
                    virtualizer.release();
                    virtualizer = null;
                }
            } catch (RuntimeException e) {
                Log.i(TAG, "Global virtualizer unavailable", e);
                virtualizer = null;
            }
        }
    }

    private void apply(String preset) {
        float[] curve;
        short bassStrength = 0;
        short virtualStrength = 0;
        switch (preset) {
            case PRESET_MOVIE:
                curve = new float[]{2.0f, 1.5f, 0.0f, -0.5f, 1.5f, 2.0f, 1.5f};
                bassStrength = 150;
                virtualStrength = 500;
                break;
            case PRESET_MUSIC:
                curve = new float[]{1.0f, 0.5f, 0.0f, 0.0f, 0.5f, 1.0f, 0.5f};
                virtualStrength = 250;
                break;
            case PRESET_VOICE:
                curve = new float[]{-3.0f, -2.0f, 0.0f, 2.0f, 3.0f, 1.0f, -2.0f};
                break;
            case PRESET_BASS:
                curve = new float[]{4.0f, 3.5f, 2.0f, 0.5f, -1.0f, -2.0f, -2.0f};
                bassStrength = 650;
                break;
            default:
                throw new IllegalArgumentException("Unknown preset: " + preset);
        }
        applyEqualizerCurve(curve);
        setOptionalEffect(bassBoost, bassStrength);
        setOptionalEffect(virtualizer, virtualStrength);
        if (!equalizer.hasControl() || !equalizer.getEnabled()) {
            throw new IllegalStateException("The output equalizer lost control.");
        }
    }

    private void applyEqualizerCurve(float[] curveDb) {
        short bandCount = equalizer.getNumberOfBands();
        short[] range = equalizer.getBandLevelRange();
        if (bandCount <= 0 || range == null || range.length < 2) {
            throw new IllegalStateException("No usable output equalizer bands are exposed.");
        }
        for (short band = 0; band < bandCount; band++) {
            int frequencyHz = Math.max(1, equalizer.getCenterFreq(band) / 1000);
            float gainDb = interpolateCurve(frequencyHz, curveDb);
            int gainMilliBel = Math.round(gainDb * 100.0f);
            gainMilliBel = Math.max(range[0], Math.min(range[1], gainMilliBel));
            equalizer.setBandLevel(band, (short) gainMilliBel);
        }
    }

    private float interpolateCurve(int frequencyHz, float[] curveDb) {
        if (frequencyHz <= PROFILE_FREQUENCIES[0]) return curveDb[0];
        int last = PROFILE_FREQUENCIES.length - 1;
        if (frequencyHz >= PROFILE_FREQUENCIES[last]) return curveDb[last];
        for (int i = 0; i < last; i++) {
            int lowHz = PROFILE_FREQUENCIES[i];
            int highHz = PROFILE_FREQUENCIES[i + 1];
            if (frequencyHz <= highHz) {
                float fraction = (float) (Math.log(frequencyHz) - Math.log(lowHz))
                        / (float) (Math.log(highHz) - Math.log(lowHz));
                return curveDb[i] + (curveDb[i + 1] - curveDb[i]) * fraction;
            }
        }
        return curveDb[last];
    }

    private void setOptionalEffect(BassBoost effect, short strength) {
        if (effect == null) return;
        if (strength == 0) {
            effect.setEnabled(false);
        } else {
            effect.setStrength(strength);
            effect.setEnabled(true);
        }
    }

    private void setOptionalEffect(Virtualizer effect, short strength) {
        if (effect == null) return;
        if (strength == 0) {
            effect.setEnabled(false);
        } else {
            effect.setStrength(strength);
            effect.setEnabled(true);
        }
    }

    private String titleFor(String preset) {
        switch (preset) {
            case PRESET_MOVIE: return "Movie";
            case PRESET_MUSIC: return "Music";
            case PRESET_VOICE: return "Voice";
            case PRESET_BASS: return "Bass";
            default: return "Sound";
        }
    }

    private Notification buildNotification(String text) {
        Intent stopIntent = new Intent(this, OutputEffectService.class).setAction(ACTION_STOP);
        int flags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= 23) flags |= PendingIntent.FLAG_IMMUTABLE;
        PendingIntent stop = PendingIntent.getService(this, 2, stopIntent, flags);
        Notification.Builder builder = Build.VERSION.SDK_INT >= 26
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);
        return builder.setSmallIcon(android.R.drawable.ic_media_play)
                .setContentTitle("Spatial Sound")
                .setContentText(text)
                .setOngoing(true)
                .addAction(android.R.drawable.ic_media_pause, "Turn off", stop)
                .build();
    }

    private void updateNotification(String text) {
        ((NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE))
                .notify(NOTIFICATION_ID, buildNotification(text));
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= 26) {
            NotificationChannel channel = new NotificationChannel(CHANNEL_ID,
                    "Sound preset", NotificationManager.IMPORTANCE_LOW);
            channel.setDescription("Visible while a system audio preset is active");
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

    @Override public void onDestroy() {
        releaseEffects();
        stopForeground(true);
        announce("Sound effects off");
        super.onDestroy();
    }

    private void releaseEffects() {
        if (equalizer != null) { try { equalizer.setEnabled(false); } catch (RuntimeException ignored) { } equalizer.release(); equalizer = null; }
        if (bassBoost != null) { try { bassBoost.setEnabled(false); } catch (RuntimeException ignored) { } bassBoost.release(); bassBoost = null; }
        if (virtualizer != null) { try { virtualizer.setEnabled(false); } catch (RuntimeException ignored) { } virtualizer.release(); virtualizer = null; }
    }

    @Override public IBinder onBind(Intent intent) { return null; }
}
