// SPDX-License-Identifier: Apache-2.0
package org.pdx217.audio.settings;

import android.content.ActivityNotFoundException;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.media.AudioManager;
import android.media.audiofx.AudioEffect;
import android.os.Bundle;
import android.view.MenuItem;
import android.widget.Toast;

import androidx.preference.Preference;
import androidx.preference.PreferenceScreen;
import androidx.preference.PreferenceCategory;
import androidx.preference.SwitchPreferenceCompat;

import com.android.settingslib.collapsingtoolbar.CollapsingToolbarAppCompatActivity;
import com.android.settingslib.widget.SettingsBasePreferenceFragment;
import com.android.settingslib.widget.FooterPreference;

import java.util.UUID;

public final class AudioSettingsActivity extends CollapsingToolbarAppCompatActivity {
    private static final String SONY = "com.sonyericsson.soundenhancement";
    private static final UUID DAP = UUID.fromString("9d4921da-8225-4f29-aefa-39537a04bcaa");

    @Override
    public void onCreate(Bundle state) {
        super.onCreate(state);
        showPage(this, R.string.title, new AudioPreferences());
    }

    @Override
    public boolean onOptionsItemSelected(MenuItem item) {
        if (item.getItemId() == android.R.id.home) {
            finish();
            return true;
        }
        return super.onOptionsItemSelected(item);
    }

    private static void showPage(CollapsingToolbarAppCompatActivity activity, int title,
            SettingsBasePreferenceFragment fragment) {
        activity.setTitle(title);
        if (activity.getSupportActionBar() != null) {
            activity.getSupportActionBar().setDisplayHomeAsUpEnabled(true);
        }
        final int container = com.android.settingslib.collapsingtoolbar.R.id.content_frame;
        if (activity.getSupportFragmentManager().findFragmentById(container) == null) {
            activity.getSupportFragmentManager().beginTransaction()
                    .replace(container, fragment).commit();
        }
    }

    private static Intent component(String pkg, String className) {
        return new Intent().setComponent(new ComponentName(pkg, pkg + "." + className));
    }

    private static Intent playbackIntent(Context context) {
        Intent dolby = component(SONY, "PlaybackEffectPresetMenuForDolbyAudioV3Activity");
        if (context.getPackageManager().resolveActivity(dolby, 0) != null) {
            return dolby;
        }
        Intent preferred = component(SONY, "PlaybackEffectPresetMenuForAudioV3Activity");
        if (context.getPackageManager().resolveActivity(preferred, 0) != null) {
            return preferred;
        }
        return component(SONY, "PlaybackEffectPresetMenuV3Activity");
    }

    static Intent dolbyIntent(Context context) {
        return new Intent("com.dolby.LAUNCH_DS_APP").setComponent(new ComponentName(
                "com.dolby.daxappui2", "com.dolby.daxappui2.MainActivity"));
    }

    private static int windParameter(Context context, String key) {
        try {
            AudioManager audio = context.getSystemService(AudioManager.class);
            if (audio == null) return -1;
            String value = audio.getParameters(key);
            if (value != null) {
                for (String entry : value.split(";")) {
                    if ((key + "=1").equals(entry.trim())) return 1;
                    if ((key + "=0").equals(entry.trim())) return 0;
                }
            }
        } catch (RuntimeException ignored) {
            // A missing HAL response is not a supported setting.
        }
        return -1;
    }

    private static boolean dolbyRegistered() {
        try {
            AudioEffect.Descriptor[] effects = AudioEffect.queryEffects();
            if (effects != null) {
                for (AudioEffect.Descriptor effect : effects) {
                    if (DAP.equals(effect.uuid)) return true;
                }
            }
        } catch (RuntimeException ignored) {
            // Registration is distinct from playback or effect enablement.
        }
        return false;
    }

    private static Preference row(Context context, String key, int title, int summary) {
        Preference pref = new Preference(context);
        pref.setKey(key);
        pref.setTitle(title);
        pref.setSummary(summary);
        pref.setIconSpaceReserved(false);
        pref.setPersistent(false);
        return pref;
    }

    private static boolean launch(Context context, Intent intent) {
        try {
            context.startActivity(intent);
        } catch (ActivityNotFoundException | SecurityException e) {
            Toast.makeText(context, R.string.unavailable, Toast.LENGTH_SHORT).show();
        }
        return true;
    }

    public static final class AudioPreferences extends SettingsBasePreferenceFragment {
        private Preference playback;
        private Preference dolby;
        private SwitchPreferenceCompat wind;

        @Override
        public void onCreatePreferences(Bundle state, String rootKey) {
            Context context = getPreferenceManager().getContext();
            PreferenceScreen screen = getPreferenceManager().createPreferenceScreen(context);
            PreferenceCategory quality = new PreferenceCategory(context);
            quality.setTitle(R.string.sound_quality);
            screen.addPreference(quality);

            dolby = row(context, "dolby", R.string.dolby, R.string.dolby_summary);
            dolby.setIcon(R.drawable.ic_dolby_tile);
            dolby.setOnPreferenceClickListener(pref ->
                    launch(requireContext(), dolbyIntent(requireContext())));
            quality.addPreference(dolby);
            playback = row(context, "playback", R.string.playback, R.string.playback_summary);
            playback.setOnPreferenceClickListener(pref ->
                    launch(requireContext(), playbackIntent(requireContext())));
            quality.addPreference(playback);

            wind = new SwitchPreferenceCompat(context);
            wind.setKey("wind");
            wind.setTitle(R.string.wind);
            wind.setSummary(R.string.wind_summary);
            wind.setPersistent(false);
            wind.setIconSpaceReserved(false);
            wind.setOnPreferenceChangeListener((pref, value) -> {
                if (!(value instanceof Boolean)) return false;
                Context c = requireContext();
                if (windParameter(c, "wind_nr_supported") != 1) return false;
                int enabled = (Boolean) value ? 1 : 0;
                try {
                    AudioManager audio = c.getSystemService(AudioManager.class);
                    if (audio != null) {
                        audio.setParameters("wind_nr_enabled=" + enabled);
                        if (windParameter(c, "wind_nr_enabled") == enabled) return true;
                    }
                } catch (RuntimeException ignored) {
                    // Keep the last confirmed HAL state.
                }
                Toast.makeText(c, R.string.unavailable, Toast.LENGTH_SHORT).show();
                return false;
            });
            quality.addPreference(wind);

            FooterPreference info = new FooterPreference(context);
            info.setKey("sound_quality_info");
            info.setTitle(R.string.sound_quality_info);
            info.setSelectable(false);
            info.setPersistent(false);
            screen.addPreference(info);
            setPreferenceScreen(screen);
            refresh();
        }

        @Override
        public void onResume() {
            super.onResume();
            refresh();
        }

        private void refresh() {
            if (playback == null) return;
            Context c = requireContext();
            playback.setEnabled(c.getPackageManager().resolveActivity(playbackIntent(c), 0) != null);
            dolby.setEnabled(dolbyRegistered()
                    && c.getPackageManager().resolveActivity(dolbyIntent(c), 0) != null);
            dolby.setSummary(R.string.dolby_summary);
            int enabled = windParameter(c, "wind_nr_enabled");
            boolean supported = windParameter(c, "wind_nr_supported") == 1 && enabled >= 0;
            wind.setEnabled(supported);
            wind.setChecked(enabled == 1);
            wind.setSummary(supported ? R.string.wind_summary : R.string.recording_unsupported);
        }
    }
}
