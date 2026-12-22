/*
 * Copyright (c) 2025 Alcatraz323 <alcatraz32323@gmail.com>
 * Copyright (C) 2025 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Adapted from XperiaHaptics MediaVibrationSettingsFragment for PDX217.
 */
package org.pdx217.audio.settings;

import android.content.ContentResolver;
import android.database.ContentObserver;
import android.media.AudioManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.view.MenuItem;
import android.widget.Toast;

import androidx.preference.ListPreference;
import androidx.preference.PreferenceScreen;
import androidx.preference.SeekBarPreference;

import com.android.settingslib.collapsingtoolbar.CollapsingToolbarAppCompatActivity;
import com.android.settingslib.widget.MainSwitchPreference;
import com.android.settingslib.widget.FooterPreference;
import com.android.settingslib.widget.SettingsBasePreferenceFragment;

import org.pdx217.dvs.audio.VolumeBridge;

public final class DvsSettingsActivity extends CollapsingToolbarAppCompatActivity {
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        setTitle(R.string.pdx_dvs_title);
        if (getSupportActionBar() != null) {
            getSupportActionBar().setDisplayHomeAsUpEnabled(true);
        }
        final int container = com.android.settingslib.collapsingtoolbar.R.id.content_frame;
        if (getSupportFragmentManager().findFragmentById(container) == null) {
            getSupportFragmentManager().beginTransaction()
                    .replace(container, new DvsPreferences()).commit();
        }
    }

    @Override public boolean onOptionsItemSelected(MenuItem item) {
        if (item.getItemId() == android.R.id.home) {
            finish();
            return true;
        }
        return super.onOptionsItemSelected(item);
    }

    public static final class DvsPreferences extends SettingsBasePreferenceFragment {
        private static final String BT_DELAY = "somc.media_vibration_bt_delay";
        private static final String SYNC_DELAY = "pdx217.dvs.sync_delay";
        private MainSwitchPreference mSwitch;
        private ListPreference mLevel;
        private SeekBarPreference mSync;
        private SeekBarPreference mBluetooth;
        private AudioManager mAudio;
        private boolean mObserving;
        private final ContentObserver mObserver =
                new ContentObserver(new Handler(Looper.getMainLooper())) {
            @Override public void onChange(boolean selfChange) {
                if (isAdded()) refresh();
            }
        };

        @Override public void onCreatePreferences(Bundle state, String rootKey) {
            final android.content.Context c = getPreferenceManager().getContext();
            mAudio = c.getSystemService(AudioManager.class);
            PreferenceScreen screen = getPreferenceManager().createPreferenceScreen(c);

            mSwitch = new MainSwitchPreference(c);
            mSwitch.setKey(VolumeBridge.ENABLE);
            mSwitch.setTitle(R.string.pdx_dvs_enable);
            mSwitch.setPersistent(false);
            mSwitch.setIconSpaceReserved(false);
            screen.addPreference(mSwitch);

            mLevel = new ListPreference(c);
            mLevel.setKey(VolumeBridge.LEVEL);
            mLevel.setTitle(R.string.pdx_dvs_intensity);
            mLevel.setDialogTitle(R.string.pdx_dvs_intensity);
            mLevel.setEntries(new CharSequence[] { "1", "2", "3" });
            mLevel.setEntryValues(new CharSequence[] { "1", "2", "3" });
            mLevel.setSummaryProvider(ListPreference.SimpleSummaryProvider.getInstance());
            mLevel.setPersistent(false);
            mLevel.setIconSpaceReserved(false);
            screen.addPreference(mLevel);

            mSync = slider(c, "pdx217_dvs_sync_ui", R.string.pdx_dvs_sync, 0, 500);
            screen.addPreference(mSync);
            mBluetooth = slider(c, "pdx217_dvs_bt_ui", R.string.pdx_dvs_bt_delay, 0, 500);
            mBluetooth.setSummary(R.string.pdx_dvs_bt_summary);
            screen.addPreference(mBluetooth);

            FooterPreference help = new FooterPreference(c);
            help.setKey("pdx217_dvs_help");
            help.setTitle(c.getString(R.string.pdx_dvs_help_title) + "\n\n"
                    + c.getString(R.string.pdx_dvs_help));
            help.setSelectable(false);
            help.setPersistent(false);
            screen.addPreference(help);

            mSwitch.setOnPreferenceChangeListener((pref, value) -> {
                if (!(value instanceof Boolean)) return false;
                try {
                    int level = (Boolean) value ? Math.max(1, VolumeBridge.level(requireContext())) : 0;
                    if (!VolumeBridge.setIntensity(requireContext(), level)) return failed();
                    mLevel.setEnabled((Boolean) value);
                    return true;
                } catch (RuntimeException e) { return failed(); }
            });
            mLevel.setOnPreferenceChangeListener((pref, value) -> {
                try {
                    int level = Integer.parseInt(value.toString());
                    if (level < 1 || level > 3) return false;
                    return VolumeBridge.setIntensity(requireContext(), level) || failed();
                } catch (RuntimeException e) { return failed(); }
            });
            mSync.setOnPreferenceChangeListener((pref, value) ->
                    value instanceof Integer && writeDelay(SYNC_DELAY, (Integer) value, 500));
            mBluetooth.setOnPreferenceChangeListener((pref, value) ->
                    value instanceof Integer && writeDelay(BT_DELAY, (Integer) value, 500));
            setPreferenceScreen(screen);
            refresh();
        }

        @Override public void onResume() {
            super.onResume();
            if (!mObserving) {
                ContentResolver cr = requireContext().getContentResolver();
                cr.registerContentObserver(Settings.System.getUriFor(VolumeBridge.ENABLE),
                        false, mObserver);
                cr.registerContentObserver(Settings.System.getUriFor(VolumeBridge.LEVEL),
                        false, mObserver);
                mObserving = true;
            }
            refresh();
        }

        @Override public void onPause() {
            if (mObserving) {
                requireContext().getContentResolver().unregisterContentObserver(mObserver);
                mObserving = false;
            }
            super.onPause();
        }

        private SeekBarPreference slider(android.content.Context c, String key,
                int title, int min, int max) {
            SeekBarPreference pref = new SeekBarPreference(c);
            pref.setKey(key);
            pref.setTitle(title);
            pref.setMin(min);
            pref.setMax(max);
            pref.setShowSeekBarValue(true);
            pref.setUpdatesContinuously(false);
            pref.setPersistent(false);
            pref.setIconSpaceReserved(false);
            return pref;
        }

        private int readDelay(String key, int max) {
            if (mAudio == null) return -1;
            try {
                String response = mAudio.getParameters(key);
                if (response == null) return -1;
                for (String entry : response.split(";")) {
                    if (!entry.startsWith(key + "=")) continue;
                    int value = Integer.parseInt(entry.substring(key.length() + 1).trim());
                    return value >= 0 && value <= max ? value : -1;
                }
            } catch (RuntimeException ignored) {
                // Never display an unconfirmed value.
            }
            return -1;
        }

        private boolean writeDelay(String key, int delay, int max) {
            if (mAudio == null || delay < 0 || delay > max) return false;
            try {
                mAudio.setParameters(key + "=" + delay);
                return readDelay(key, max) == delay || failed();
            } catch (RuntimeException e) { return failed(); }
        }

        private void refresh() {
            ContentResolver cr = requireContext().getContentResolver();
            boolean enabled = Settings.System.getInt(cr, VolumeBridge.ENABLE, 0) == 1;
            mSwitch.setChecked(enabled);
            mLevel.setValue(Integer.toString(Math.max(1, VolumeBridge.level(requireContext()))));
            mLevel.setEnabled(enabled);
            int delay = readDelay(SYNC_DELAY, 500);
            mSync.setEnabled(delay >= 0);
            if (delay >= 0) mSync.setValue(delay);
            int bt = readDelay(BT_DELAY, 500);
            mBluetooth.setEnabled(bt >= 0);
            if (bt >= 0) mBluetooth.setValue(bt);
        }

        private boolean failed() {
            Toast.makeText(requireContext(), R.string.pdx_dvs_write_failed,
                    Toast.LENGTH_SHORT).show();
            return false;
        }
    }
}
