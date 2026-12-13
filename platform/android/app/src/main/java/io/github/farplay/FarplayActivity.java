// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package io.github.farplay;

import android.content.Context;
import android.net.wifi.WifiManager;
import android.os.Bundle;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

public class FarplayActivity extends SDLActivity {
    private WifiManager.MulticastLock multicastLock;
    private WifiManager.WifiLock wifiLock;

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        WifiManager wifi = (WifiManager) getApplicationContext().getSystemService(Context.WIFI_SERVICE);
        if (wifi != null) {
            // Without this lock many phones drop the broadcast replies consoles send during discovery
            multicastLock = wifi.createMulticastLock("farplay:discovery");
            multicastLock.setReferenceCounted(false);
            // Keeps the Wi-Fi radio out of power save while streaming, which otherwise adds latency
            wifiLock = wifi.createWifiLock(WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "farplay:stream");
            wifiLock.setReferenceCounted(false);
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        try {
            if (multicastLock != null) multicastLock.acquire();
            if (wifiLock != null) wifiLock.acquire();
        } catch (RuntimeException e) {
            // Only a loss of comfort: discovery falls back to the direct network search
        }
    }

    @Override
    protected void onPause() {
        try {
            if (multicastLock != null && multicastLock.isHeld()) multicastLock.release();
            if (wifiLock != null && wifiLock.isHeld()) wifiLock.release();
        } catch (RuntimeException e) {
            // Nothing to do
        }
        super.onPause();
    }
}
