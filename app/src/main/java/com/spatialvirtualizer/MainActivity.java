package com.spatialvirtualizer;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Build;
import android.os.Bundle;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/** Simple preset selector for the device's global output-mix effects. */
public final class MainActivity extends Activity {
    private TextView status;
    private final BroadcastReceiver statusReceiver = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            if (OutputEffectService.ACTION_STATUS.equals(intent.getAction()) && status != null) {
                status.setText(intent.getStringExtra(OutputEffectService.EXTRA_STATUS));
            }
        }
    };

    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        buildScreen();
    }

    @Override protected void onStart() {
        super.onStart();
        IntentFilter filter = new IntentFilter(OutputEffectService.ACTION_STATUS);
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
        root.setPadding(pad, dp(34), pad, pad);
        root.setGravity(Gravity.TOP);
        root.setBackgroundColor(0xFFF5F5F7);

        TextView title = new TextView(this);
        title.setText("Spatial Sound");
        title.setTextSize(30);
        title.setTextColor(0xFF16161A);
        title.setTypeface(null, android.graphics.Typeface.BOLD);
        root.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("Choose a sound preset");
        subtitle.setTextSize(16);
        subtitle.setTextColor(0xFF55555D);
        subtitle.setPadding(0, dp(6), 0, dp(22));
        root.addView(subtitle);

        addPreset(root, "Movie", "Wider presentation with balanced dialogue", OutputEffectService.PRESET_MOVIE);
        addPreset(root, "Music", "Balanced detail for everyday listening", OutputEffectService.PRESET_MUSIC);
        addPreset(root, "Voice", "Clearer speech and reduced low-end", OutputEffectService.PRESET_VOICE);
        addPreset(root, "Bass", "More low-frequency weight", OutputEffectService.PRESET_BASS);

        Button off = new Button(this);
        off.setText("Sound effects off");
        off.setOnClickListener(v -> {
            stopService(new Intent(this, OutputEffectService.class));
            setStatus("Effects off");
        });
        root.addView(off, matchWrap());

        status = new TextView(this);
        status.setText("Choose a preset. Support depends on the phone's audio effects.");
        status.setTextSize(14);
        status.setTextColor(0xFF185C37);
        status.setPadding(0, dp(18), 0, 0);
        root.addView(status);

        TextView note = new TextView(this);
        note.setText("No audio is captured or replayed by this app. It asks Android to apply an available output-mix effect, so supported devices process the original playback without a second audio copy.");
        note.setTextSize(13);
        note.setTextColor(0xFF55555D);
        note.setPadding(0, dp(14), 0, 0);
        root.addView(note);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(root);
        setContentView(scroll);
    }

    private void addPreset(LinearLayout root, String title, String description, String preset) {
        Button button = new Button(this);
        button.setText(title + "\n" + description);
        button.setAllCaps(false);
        button.setTextSize(16);
        button.setOnClickListener(v -> applyPreset(preset, title));
        LinearLayout.LayoutParams params = matchWrap();
        params.bottomMargin = dp(8);
        root.addView(button, params);
    }

    private void applyPreset(String preset, String label) {
        setStatus("Applying " + label + " preset…");
        Intent service = new Intent(this, OutputEffectService.class)
                .setAction(OutputEffectService.ACTION_APPLY)
                .putExtra(OutputEffectService.EXTRA_PRESET, preset);
        if (Build.VERSION.SDK_INT >= 26) startForegroundService(service);
        else startService(service);
    }

    private void setStatus(String text) { if (status != null) status.setText(text); }
    private int dp(int value) { return (int) (value * getResources().getDisplayMetrics().density + 0.5f); }
    private LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
    }
}
