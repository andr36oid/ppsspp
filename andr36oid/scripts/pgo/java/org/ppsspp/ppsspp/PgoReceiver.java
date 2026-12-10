package org.ppsspp.ppsspp;
import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;
public final class PgoReceiver extends BroadcastReceiver {
    private static native String dumpProfile();
    @Override public void onReceive(Context context, Intent intent) {
        if (!"org.ppsspp.ppsspp.pgo.DUMP_PROFILE".equals(intent.getAction())) return;
        try {
            System.loadLibrary("ppsspp_jni");
            String result = dumpProfile();
            Log.i("A35PGO", result);
            setResultCode(result.startsWith("OK ") ? Activity.RESULT_OK : Activity.RESULT_CANCELED);
            setResultData(result);
        } catch (LinkageError | RuntimeException error) {
            Log.e("A35PGO", "Profile dump failed", error);
            setResultCode(Activity.RESULT_CANCELED);
            setResultData("ERROR " + error.toString());
        }
    }
}
