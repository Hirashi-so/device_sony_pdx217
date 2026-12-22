// SPDX-License-Identifier: Apache-2.0
package org.pdx217.audio.settings;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.ComponentName;
import android.content.Intent;
import android.os.Bundle;
import android.util.Log;
import android.widget.Toast;

public final class TilePreferencesActivity extends Activity {
    private static final String TAG = "Pdx217AudioTilePrefs";

    @Override
    public void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            ComponentName tile = getIntent().getParcelableExtra(
                    Intent.EXTRA_COMPONENT_NAME, ComponentName.class);
            if (tile == null || !getPackageName().equals(tile.getPackageName())) {
                Log.w(TAG, "Missing or unrelated tile component");
                return;
            }
            Intent target;
            switch (tile.getClassName()) {
                case "org.pdx217.dvs.audio.DvsTileService":
                    target = new Intent(this, DvsSettingsActivity.class);
                    break;
                case "org.pdx217.audio.settings.DolbyTileService":
                    target = AudioSettingsActivity.dolbyIntent(this);
                    break;
                default:
                    Log.w(TAG, "Unknown audio tile: " + tile);
                    return;
            }
            Log.i(TAG, "Open " + tile.getClassName() + " -> " + target.getComponent());
            startActivity(target);
        } catch (ActivityNotFoundException | SecurityException e) {
            Log.e(TAG, "Audio settings launch failed", e);
            Toast.makeText(this, R.string.unavailable, Toast.LENGTH_SHORT).show();
        } finally {
            finish();
        }
    }
}
