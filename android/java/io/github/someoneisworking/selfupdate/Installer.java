package io.github.someoneisworking.selfupdate;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.content.pm.SigningInfo;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.ref.WeakReference;
import java.util.HashSet;
import java.util.Set;

/** The app replaced by a newer APK through the system's installer, which asks the player. */
final class Installer {
    private static final int BUFFER = 1 << 16;
    /** Why the last package handed over was not installed, until native code takes it. */
    private static String failure = "";
    /** Whose screen the system's question belongs on; a receiver's context knows none. */
    private static WeakReference<Activity> asking = new WeakReference<>(null);

    private Installer() {
    }

    /** "" when the player lets this app install packages; else opens that setting and says so. */
    static String allowed(Activity activity) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O || activity.getPackageManager().canRequestPackageInstalls()) {
            return "";
        }
        activity.runOnUiThread(() -> activity.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                Uri.parse("package:" + activity.getPackageName()))));
        return "Android asks you first: allow this app to install apps, then try again";
    }

    /** "" when the APK is this app, newer, by the same signer and of the version it should be. */
    static String check(Context context, String path, String version) {
        PackageManager packages = context.getPackageManager();
        String name = context.getPackageName();
        PackageInfo fresh = packages.getPackageArchiveInfo(path, signerFlag());
        if (fresh == null) {
            return "the download is not an Android package";
        }
        if (!name.equals(fresh.packageName)) {
            return "the download is another app, " + fresh.packageName;
        }
        if (!version.equals(fresh.versionName)) {
            return "the package holds version " + fresh.versionName + ", not " + version;
        }
        PackageInfo present;
        try {
            present = packages.getPackageInfo(name, signerFlag());
        } catch (PackageManager.NameNotFoundException error) {
            return "this app is not installed as " + name;
        }
        if (code(fresh) <= code(present)) {
            return "the package is not newer than the installed one";
        }
        Set<String> mine = signers(present);
        // A rotated key carries the keys before it in its history.
        if (mine.isEmpty() || !signers(fresh).containsAll(mine)) {
            return "the package is not signed by the key this app is";
        }
        return "";
    }

    /** Hands the APK to the system, which asks the player; "" when it took it. */
    static String install(Activity context, String path) {
        asking = new WeakReference<>(context);
        PackageInstaller installer = context.getPackageManager().getPackageInstaller();
        PackageInstaller.SessionParams params =
                new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        params.setAppPackageName(context.getPackageName());
        File file = new File(path);
        try {
            int id = installer.createSession(params);
            try (PackageInstaller.Session session = installer.openSession(id)) {
                try (InputStream in = new FileInputStream(file);
                     OutputStream out = session.openWrite("package", 0, file.length())) {
                    byte[] buffer = new byte[BUFFER];
                    for (int read = in.read(buffer); read >= 0; read = in.read(buffer)) {
                        out.write(buffer, 0, read);
                    }
                    session.fsync(out);
                }
                takeFailure();
                // The installer adds its status to the intent, so it must stay mutable.
                int mutable = Build.VERSION.SDK_INT >= Build.VERSION_CODES.S ? PendingIntent.FLAG_MUTABLE : 0;
                session.commit(PendingIntent.getBroadcast(context, id, new Intent(context, InstallAnswer.class),
                        PendingIntent.FLAG_UPDATE_CURRENT | mutable).getIntentSender());
            }
        } catch (IOException | RuntimeException error) {
            return "Android's installer refused it: " + error.getMessage();
        }
        return "";
    }

    /** The system wants the player's word, or says how it ended. */
    static void answered(Context context, Intent intent) {
        int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
        if (status == PackageInstaller.STATUS_SUCCESS) {
            return;
        }
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
            Intent question = question(intent);
            if (question != null) {
                Activity activity = asking.get();
                if (activity != null) {
                    activity.startActivity(question);
                } else {
                    context.startActivity(question.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                }
                return;
            }
        }
        String said = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
        synchronized (Installer.class) {
            failure = status == PackageInstaller.STATUS_FAILURE_ABORTED
                    ? "the update was cancelled"
                    : "Android did not install it: " + said;
        }
    }

    /** Why the package was not installed, once; "" until the system says. */
    static synchronized String takeFailure() {
        String taken = failure;
        failure = "";
        return taken;
    }

    @SuppressWarnings("deprecation")
    private static Intent question(Intent intent) {
        return Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU
                ? intent.getParcelableExtra(Intent.EXTRA_INTENT, Intent.class)
                : intent.getParcelableExtra(Intent.EXTRA_INTENT);
    }

    @SuppressWarnings("deprecation")
    private static int signerFlag() {
        return Build.VERSION.SDK_INT >= Build.VERSION_CODES.P
                ? PackageManager.GET_SIGNING_CERTIFICATES
                : PackageManager.GET_SIGNATURES;
    }

    @SuppressWarnings("deprecation")
    private static long code(PackageInfo info) {
        return Build.VERSION.SDK_INT >= Build.VERSION_CODES.P ? info.getLongVersionCode() : info.versionCode;
    }

    @SuppressWarnings("deprecation")
    private static Set<String> signers(PackageInfo info) {
        Signature[] all = info.signatures;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            SigningInfo signing = info.signingInfo;
            if (signing == null) {
                all = null;
            } else {
                all = signing.hasMultipleSigners() ? signing.getApkContentsSigners()
                        : signing.getSigningCertificateHistory();
            }
        }
        Set<String> found = new HashSet<>();
        if (all != null) {
            for (Signature signature : all) {
                found.add(signature.toCharsString());
            }
        }
        return found;
    }
}
