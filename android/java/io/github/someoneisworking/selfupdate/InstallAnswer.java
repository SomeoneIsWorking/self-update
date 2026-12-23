package io.github.someoneisworking.selfupdate;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

/** What the system's installer says about the package it was handed. */
public final class InstallAnswer extends BroadcastReceiver {
    @Override
    public void onReceive(Context context, Intent intent) {
        Installer.answered(context, intent);
    }
}
