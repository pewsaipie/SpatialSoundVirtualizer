package com.spatialvirtualizer;

import android.Manifest;
import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;

/** Minimal permission-first controller for the opt-in Android playback-capture prototype. */
public final class MainActivity extends Activity {
    private static final int REQUEST_RECORD_AUDIO = 41;
    private static final int REQUEST_PROJECTION = 43;
    private TextView status;
    private final BroadcastReceiver statusReceiver = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            if (CaptureService.ACTION_STATUS.equals(intent.getAction()) && status != null) {
                status.setText(intent.getStringExtra(CaptureService.EXTRA_STATUS));
            }
        }
    };

    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        buildScreen();
    }

    @Override protected void onStart() {
        super.onStart();
        IntentFilter filter = new IntentFilter(CaptureService.ACTION_STATUS);
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(statusReceiver, filter, Context.RECEIVER_NOT_EXPORTED);
        } else {
            registerReceiver(statusReceiver, filter);
        }
    }

    @Override protected void onStop() {
        super.onStop();
        try { unregisterReceiver(statusReceiver); } catch (IllegalArgumentException ignored) { }
    }

    private void buildScreen() {
        int pad = dp(24);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(pad, dp(28), pad, pad);
        root.setGravity(Gravity.TOP);
        root.setBackgroundColor(0xFFF5F5F7);

        TextView title = new TextView(this);
        title.setText("Spatial Sound");
        title.setTextSize(30);
        title.setTextColor(0xFF16161A);
        title.setTypeface(null, android.graphics.Typeface.BOLD);
        root.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("Opt-in playback capture · stereo width prototype");
        subtitle.setTextSize(14);
        subtitle.setTextColor(0xFF55555D);
        subtitle.setPadding(0, dp(6), 0, dp(18));
        root.addView(subtitle);

        TextView explanation = new TextView(this);
        explanation.setText("Start a capture session, approve Android’s prompt, then switch to your music app. Android only supplies audio from apps that permit playback capture. Protected audio or apps that block capture may be silent here. Capture is a copy: the original keeps playing, so this prototype can sound doubled. Captured audio is processed locally and is not saved.");
        explanation.setTextSize(15);
        explanation.setTextColor(0xFF282830);
        explanation.setPadding(0, 0, 0, dp(18));
        root.addView(explanation);

        Button start = new Button(this);
        start.setText("Start audio capture");
        start.setOnClickListener(v -> requestCapturePermissions());
        root.addView(start, matchWrap());

        Button stop = new Button(this);
        stop.setText("Stop capture");
        stop.setOnClickListener(v -> {
            stopService(new Intent(this, CaptureService.class));
            setStatus("Capture stopped.");
        });
        root.addView(stop, matchWrap());

        TextView amountLabel = new TextView(this);
        amountLabel.setText("Stereo width (experimental)");
        amountLabel.setTextSize(16);
        amountLabel.setTypeface(null, android.graphics.Typeface.BOLD);
        amountLabel.setPadding(0, dp(22), 0, dp(4));
        root.addView(amountLabel);

        SeekBar width = new SeekBar(this);
        width.setMax(100);
        width.setProgress(getPreferences(MODE_PRIVATE).getInt("width", 35));
        width.setContentDescription("Stereo width amount");
        width.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                getPreferences(MODE_PRIVATE).edit().putInt("width", progress).apply();
            }
            @Override public void onStartTrackingTouch(SeekBar seekBar) { }
            @Override public void onStopTrackingTouch(SeekBar seekBar) { }
        });
        root.addView(width, matchWrap());

        TextView caveat = new TextView(this);
        caveat.setText("This first build is a capture + mild mid/side stereo-width experiment, not a Dolby Atmos decoder or a finished HRTF renderer. Android does not let a normal app override capture restrictions imposed by another app.");
        caveat.setTextSize(13);
        caveat.setTextColor(0xFF55555D);
        caveat.setPadding(0, dp(8), 0, dp(18));
        root.addView(caveat);

        status = new TextView(this);
        status.setText("Not capturing. Start explicitly when you are ready.");
        status.setTextSize(14);
        status.setTextColor(0xFF185C37);
        root.addView(status);

        setContentView(root);
    }

    private void requestCapturePermissions() {
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, REQUEST_RECORD_AUDIO);
            return;
        }
        MediaProjectionManager manager = (MediaProjectionManager) getSystemService(MEDIA_PROJECTION_SERVICE);
        startActivityForResult(manager.createScreenCaptureIntent(), REQUEST_PROJECTION);
    }

    @Override public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQUEST_RECORD_AUDIO) {
            if (grantResults.length > 0 && grantResults[0] == PackageManager.PERMISSION_GRANTED) {
                requestCapturePermissions();
            } else {
                setStatus("Microphone permission is required by Android’s playback-capture API. No microphone recording is performed by this app.");
            }
        }
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_PROJECTION) return;
        if (resultCode != Activity.RESULT_OK || data == null) {
            setStatus("Android capture permission was not granted.");
            return;
        }
        Intent service = new Intent(this, CaptureService.class)
                .putExtra(CaptureService.EXTRA_RESULT_CODE, resultCode)
                .putExtra(CaptureService.EXTRA_RESULT_DATA, data);
        if (Build.VERSION.SDK_INT >= 26) startForegroundService(service);
        else startService(service);
        setStatus("Starting capture. Switch to a media app; capture depends on that app’s policy.");
    }

    private void setStatus(String text) { if (status != null) status.setText(text); }
    private int dp(int value) { return (int) (value * getResources().getDisplayMetrics().density + 0.5f); }
    private LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
    }
}
