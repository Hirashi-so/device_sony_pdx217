// SPDX-License-Identifier: Apache-2.0
package org.pdx217.camera.keysettings;

import android.content.Context;
import android.os.Bundle;
import android.provider.Settings;
import android.widget.Toast;

import androidx.preference.ListPreference;
import androidx.preference.PreferenceScreen;

import com.android.settingslib.collapsingtoolbar.CollapsingToolbarAppCompatActivity;
import com.android.settingslib.widget.MainSwitchPreference;
import com.android.settingslib.widget.SettingsBasePreferenceFragment;

public final class CameraKeySettingsActivity extends CollapsingToolbarAppCompatActivity {
    @Override
    public void onCreate(Bundle state) {
        super.onCreate(state);
        setTitle(R.string.title);
        if (getSupportActionBar() != null) {
            getSupportActionBar().setDisplayHomeAsUpEnabled(true);
        }
        if (getSupportFragmentManager().findFragmentById(
                com.android.settingslib.collapsingtoolbar.R.id.content_frame) == null) {
            getSupportFragmentManager().beginTransaction()
                    .replace(com.android.settingslib.collapsingtoolbar.R.id.content_frame,
                            new ShutterPreferences())
                    .commit();
        }
    }

    public static final class ShutterPreferences extends SettingsBasePreferenceFragment {
        private static final String ENABLE = "camera_long_press_gesture_disabled";
        private static final String TARGET = "pdx217_camera_key_package";
        private static final String PHOTO = "com.sonymobile.photopro";
        private static final String CAMERA = "jp.co.sony.mc.cameraapp";

        private MainSwitchPreference mEnable;
        private ListPreference mTarget;

        @Override
        public void onCreatePreferences(Bundle state, String rootKey) {
            Context context = getPreferenceManager().getContext();
            PreferenceScreen screen = getPreferenceManager().createPreferenceScreen(context);

            mEnable = new MainSwitchPreference(context);
            mEnable.setKey(ENABLE);
            mEnable.setPersistent(false);
            mEnable.setIconSpaceReserved(false);
            mEnable.setTitle(R.string.enable);
            mEnable.setSummary(R.string.enable_summary);
            screen.addPreference(mEnable);

            mTarget = new ListPreference(context);
            mTarget.setKey(TARGET);
            mTarget.setPersistent(false);
            mTarget.setIconSpaceReserved(false);
            mTarget.setTitle(R.string.target);
            mTarget.setDialogTitle(R.string.target);
            mTarget.setEntries(new CharSequence[] {
                    getText(R.string.photopro), getText(R.string.camera) });
            mTarget.setEntryValues(new CharSequence[] { PHOTO, CAMERA });
            mTarget.setSummaryProvider(ListPreference.SimpleSummaryProvider.getInstance());
            screen.addPreference(mTarget);

            // Secure settings remain the only source of truth for both Sony apps.
            mEnable.setOnPreferenceChangeListener((preference, value) -> {
                boolean enabled = (Boolean) value;
                if (!Settings.Secure.putInt(requireContext().getContentResolver(),
                        ENABLE, enabled ? 0 : 1)) {
                    return failed();
                }
                mTarget.setEnabled(enabled);
                return true;
            });
            mTarget.setOnPreferenceChangeListener((preference, value) -> {
                if (!PHOTO.equals(value) && !CAMERA.equals(value)) return false;
                return Settings.Secure.putString(requireContext().getContentResolver(),
                        TARGET, (String) value) || failed();
            });

            setPreferenceScreen(screen);
            refresh();
        }

        @Override
        public void onResume() {
            super.onResume();
            refresh();
        }

        private void refresh() {
            Context context = requireContext();
            boolean enabled = Settings.Secure.getInt(
                    context.getContentResolver(), ENABLE, 0) == 0;
            mEnable.setChecked(enabled);
            mTarget.setEnabled(enabled);
            String target = Settings.Secure.getString(context.getContentResolver(), TARGET);
            mTarget.setValue(CAMERA.equals(target) ? CAMERA : PHOTO);
        }

        private boolean failed() {
            Toast.makeText(requireContext(), R.string.write_failed, Toast.LENGTH_SHORT).show();
            return false;
        }
    }
}
