package com.cyberrelay.app;

import android.content.Context;
import android.content.SharedPreferences;
import android.os.Build;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.webkit.JavascriptInterface;
import android.widget.Toast;

public class WebAppInterface {
    private static final String PREF_NAME = "cyberrelay_app_prefs";
    private static final String KEY_LOGGED_IN = "is_logged_in";
    private static final String KEY_USERNAME = "session_username";
    private static final String KEY_ROLE = "session_role";
    private static final String KEY_TOKEN = "session_token";
    private static final String KEY_USERS_JSON = "saved_users_json";
    private static final String KEY_FIREBASE_HOST = "firebase_host";
    private static final String KEY_FIREBASE_AUTH = "firebase_auth";
    private static final String KEY_ESP_HOST = "esp_host";

    private final Context context;
    private final SharedPreferences prefs;
    private final android.webkit.WebView webView;

    public WebAppInterface(Context context) {
        this(context, null);
    }

    public WebAppInterface(Context context, android.webkit.WebView webView) {
        this.context = context;
        this.webView = webView;
        this.prefs = context.getSharedPreferences(PREF_NAME, Context.MODE_PRIVATE);
    }

    @JavascriptInterface
    public void showToast(final String message) {
        if (message != null && !message.isEmpty()) {
            CyberNetHelper.runMain(() -> Toast.makeText(context, message, Toast.LENGTH_SHORT).show());
        }
    }

    @JavascriptInterface
    public void vibrateAlert(int milliseconds) {
        int duration = (milliseconds > 0 && milliseconds <= 2000) ? milliseconds : 200;
        try {
            Vibrator vibrator = (Vibrator) context.getSystemService(Context.VIBRATOR_SERVICE);
            if (vibrator != null && vibrator.hasVibrator()) {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    vibrator.vibrate(VibrationEffect.createOneShot(duration, VibrationEffect.DEFAULT_AMPLITUDE));
                } else {
                    vibrator.vibrate(duration);
                }
            }
        } catch (Exception ignored) {
        }
    }

    @JavascriptInterface
    public void vibrateAlert() {
        vibrateAlert(200);
    }

    @JavascriptInterface
    public String getPlatform() {
        return "ANDROID_NATIVE";
    }

    @JavascriptInterface
    public boolean isNativeApp() {
        return true;
    }

    /**
     * Store User Session Permanently onto Phone Storage (Forever until explicit logout)
     */
    @JavascriptInterface
    public boolean saveSession(String username, String role, String token) {
        try {
            SharedPreferences.Editor editor = prefs.edit();
            editor.putBoolean(KEY_LOGGED_IN, true);
            editor.putString(KEY_USERNAME, username != null ? username : "");
            editor.putString(KEY_ROLE, role != null ? role : "");
            editor.putString(KEY_TOKEN, token != null ? token : "");
            editor.putLong("session_saved_timestamp", System.currentTimeMillis());
            return editor.commit();
        } catch (Exception e) {
            return false;
        }
    }

    /**
     * Retrieve the permanently stored session JSON string
     */
    @JavascriptInterface
    public String getSession() {
        try {
            boolean isLoggedIn = prefs.getBoolean(KEY_LOGGED_IN, false);
            if (!isLoggedIn) {
                return "{}";
            }
            String username = prefs.getString(KEY_USERNAME, "");
            String role = prefs.getString(KEY_ROLE, "");
            String token = prefs.getString(KEY_TOKEN, "");
            long timestamp = prefs.getLong("session_saved_timestamp", 0);

            // Return clean JSON
            return "{\"isLoggedIn\":true,\"username\":\"" + escapeJson(username) +
                   "\",\"role\":\"" + escapeJson(role) +
                   "\",\"token\":\"" + escapeJson(token) +
                   "\",\"timestamp\":" + timestamp + "}";
        } catch (Exception e) {
            return "{}";
        }
    }

    /**
     * Clear the stored session on logout
     */
    @JavascriptInterface
    public boolean clearSession() {
        try {
            SharedPreferences.Editor editor = prefs.edit();
            editor.remove(KEY_LOGGED_IN);
            editor.remove(KEY_USERNAME);
            editor.remove(KEY_ROLE);
            editor.remove(KEY_TOKEN);
            editor.remove("session_saved_timestamp");
            return editor.commit();
        } catch (Exception e) {
            return false;
        }
    }

    /**
     * Save user accounts registered on phone
     */
    @JavascriptInterface
    public boolean saveUsersJson(String usersJson) {
        try {
            return prefs.edit().putString(KEY_USERS_JSON, usersJson).commit();
        } catch (Exception e) {
            return false;
        }
    }

    /**
     * Get user accounts registered on phone
     */
    @JavascriptInterface
    public String getUsersJson() {
        return prefs.getString(KEY_USERS_JSON, "[]");
    }

    /**
     * Save custom Firebase Configuration into Phone Preferences
     */
    @JavascriptInterface
    public boolean saveFirebaseConfig(String host, String auth) {
        try {
            SharedPreferences.Editor editor = prefs.edit();
            editor.putString(KEY_FIREBASE_HOST, host != null ? host.trim() : "");
            editor.putString(KEY_FIREBASE_AUTH, auth != null ? auth.trim() : "");
            return editor.commit();
        } catch (Exception e) {
            return false;
        }
    }

    /**
     * Retrieve saved Firebase Configuration
     */
    @JavascriptInterface
    public String getFirebaseConfig() {
        String host = prefs.getString(KEY_FIREBASE_HOST, "");
        String auth = prefs.getString(KEY_FIREBASE_AUTH, "");
        return "{\"host\":\"" + escapeJson(host) + "\",\"auth\":\"" + escapeJson(auth) + "\"}";
    }

    /**
     * Save custom ESP Host IP (e.g., http://192.168.4.1 or custom local IP)
     */
    @JavascriptInterface
    public boolean saveEspHost(String host) {
        try {
            return prefs.edit().putString(KEY_ESP_HOST, host != null ? host.trim() : "").commit();
        } catch (Exception e) {
            return false;
        }
    }

    @JavascriptInterface
    public String getEspHost() {
        return prefs.getString(KEY_ESP_HOST, "http://192.168.4.1");
    }

    /**
     * Sync live telemetry & selected metric to Android 1x2 + 4x4/4x6 Home Screen Widgets (offloads IPC to BG thread!)
     */
    @JavascriptInterface
    public void syncWidgetData(final String metric, final String primaryLabel, final String primaryValue,
                               final String primarySub, final String extraBank, final String olaEnergy, final String hwStatus) {
        syncWidgetDataFull(metric, primaryLabel, primaryValue, primarySub, extraBank, olaEnergy, hwStatus, "", false, "");
    }

    @JavascriptInterface
    public void syncWidgetDataFull(final String metric, final String primaryLabel, final String primaryValue,
                                   final String primarySub, final String extraBank, final String olaEnergy, final String hwStatus,
                                   final String mode, final boolean sirenActive, final String connSource) {
        CyberNetHelper.runBg(() -> {
            try {
                prefs.edit()
                    .putString("widget_metric", metric != null ? metric : "all_4x4")
                    .putString("widget_primary_label", primaryLabel != null ? primaryLabel : "COUNTDOWN")
                    .putString("widget_primary_value", primaryValue != null ? primaryValue : "00:00:00")
                    .putString("widget_primary_sub", primarySub != null ? primarySub : "Ready")
                    .putString("widget_extra_bank", extraBank != null ? extraBank : "0.0 hrs")
                    .putString("widget_ola_energy", olaEnergy != null ? olaEnergy : "7.0 hrs/wk")
                    .putString("widget_hw_status", hwStatus != null ? hwStatus : "0.0 W")
                    .putString("widget_mode", mode != null ? mode : "LOCKOUT")
                    .putBoolean("widget_siren", sirenActive)
                    .putString("widget_conn_source", connSource != null ? connSource : "OFFLINE")
                    .apply();
                CyberRelayWidgetProvider.refreshAllWidgetTypes(context);
            } catch (Exception ignored) {
            }
        });
    }

    @JavascriptInterface
    public void syncWidgetDataV2(final String metric, final String primaryLabel, final String primaryValue,
                                 final String primarySub, final String extraBank, final String olaEnergy,
                                 final String hwStatus, final String espTotalWh, final String mode,
                                 final boolean sirenActive, final String connSource) {
        CyberNetHelper.runBg(() -> {
            try {
                prefs.edit()
                    .putString("widget_metric", metric != null ? metric : "all_4x4")
                    .putString("widget_primary_label", primaryLabel != null ? primaryLabel : "COUNTDOWN")
                    .putString("widget_primary_value", primaryValue != null ? primaryValue : "00:00:00")
                    .putString("widget_primary_sub", primarySub != null ? primarySub : "Ready")
                    .putString("widget_extra_bank", extraBank != null ? extraBank : "0.0 hrs")
                    .putString("widget_ola_energy", olaEnergy != null ? olaEnergy : "7.0 hrs/wk")
                    .putString("widget_hw_status", hwStatus != null ? hwStatus : "0.0 W")
                    .putString("widget_esp_total_wh", espTotalWh != null ? espTotalWh : "0.000 Wh")
                    .putString("widget_mode", mode != null ? mode : "IDLE")
                    .putBoolean("widget_siren", sirenActive)
                    .putString("widget_conn_source", connSource != null ? connSource : "OFFLINE")
                    .apply();
                CyberRelayWidgetProvider.refreshAllWidgetTypes(context);
            } catch (Exception ignored) {
            }
        });
    }

    @JavascriptInterface
    public boolean saveWidgetConfig(final String jsonStr) {
        try {
            org.json.JSONObject obj = new org.json.JSONObject(jsonStr != null ? jsonStr : "{}");
            prefs.edit()
                .putString("wcfg_title", obj.optString("title", "CYBER-RELAY EV RTOS"))
                .putBoolean("wcfg_show_start", obj.optBoolean("showStart", true))
                .putBoolean("wcfg_show_sync", obj.optBoolean("showSync", true))
                .putBoolean("wcfg_show_silence", obj.optBoolean("showSilence", true))
                .putString("wcfg_preferred_type", obj.optString("preferredType", "4x4"))
                .apply();
            CyberRelayWidgetProvider.refreshAllWidgetTypes(context);
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    @JavascriptInterface
    public boolean requestPinWidget(final String widgetType) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return false;
        try {
            android.appwidget.AppWidgetManager mgr = android.appwidget.AppWidgetManager.getInstance(context);
            if (mgr == null || !mgr.isRequestPinAppWidgetSupported()) return false;
            Class<?> cls = CyberRelayWidgetProvider.class;
            if ("1x1".equals(widgetType)) cls = CyberRelayPowerWidgetProvider.class;
            else if ("1x2".equals(widgetType)) cls = CyberRelayCompactWidgetProvider.class;
            else if ("2x2".equals(widgetType)) cls = CyberRelayMeterWidgetProvider.class;
            android.content.ComponentName provider = new android.content.ComponentName(context, cls);
            return mgr.requestPinAppWidget(provider, null, null);
        } catch (Exception e) {
            return false;
        }
    }

    @JavascriptInterface
    public void saveVercelUrl(String url) {
        if (url != null) {
            prefs.edit().putString("vercel_url", url.trim().replaceAll("/+$", "")).apply();
        }
    }

    /**
     * Trigger Native Android Phone Push Notification in Status Bar (Req 4)
     */
    @JavascriptInterface
    public void showLocalNotification(String title, String body) {
        try {
            android.app.NotificationManager nm = (android.app.NotificationManager)
                    context.getSystemService(Context.NOTIFICATION_SERVICE);
            if (nm == null) return;
            String channelId = "cyberrelay_alerts";
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                android.app.NotificationChannel ch = new android.app.NotificationChannel(
                        channelId, "CyberRelay EV Alerts", android.app.NotificationManager.IMPORTANCE_HIGH);
                ch.enableVibration(true);
                ch.enableLights(true);
                nm.createNotificationChannel(ch);
            }
            android.content.Intent intent = new android.content.Intent(context, MainActivity.class);
            intent.setFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK | android.content.Intent.FLAG_ACTIVITY_CLEAR_TOP);
            int flags = android.app.PendingIntent.FLAG_UPDATE_CURRENT;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                flags |= android.app.PendingIntent.FLAG_IMMUTABLE;
            }
            android.app.PendingIntent pi = android.app.PendingIntent.getActivity(context, 0, intent, flags);
            android.app.Notification.Builder builder = (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
                    ? new android.app.Notification.Builder(context, channelId)
                    : new android.app.Notification.Builder(context);
            builder.setContentTitle(title != null ? title : "CyberRelay RTOS")
                    .setContentText(body != null ? body : "Telemetry update")
                    .setStyle(new android.app.Notification.BigTextStyle().bigText(body != null ? body : "Telemetry update"))
                    .setSmallIcon(R.drawable.ic_launcher)
                    .setContentIntent(pi)
                    .setAutoCancel(true);
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) {
                builder.setPriority(android.app.Notification.PRIORITY_HIGH);
            }
            nm.notify((int) ((System.currentTimeMillis() / 10) & 0x7FFFFFFF), builder.build());
        } catch (Exception ignored) {
        }
    }

    @JavascriptInterface
    public boolean requestNotificationPermission() {
        try {
            if (context instanceof android.app.Activity) {
                MainActivity.ensureNotificationPermission((android.app.Activity) context);
            }
            if (Build.VERSION.SDK_INT >= 33) {
                return context.checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS)
                        == android.content.pm.PackageManager.PERMISSION_GRANTED;
            }
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    @JavascriptInterface
    public boolean bindToLocalWifi(boolean bindLocal) {
        return MainActivity.bindProcessToWifi(context, bindLocal);
    }

    @JavascriptInterface
    public void saveNtfyTopic(String topic) {
        if (topic != null && !topic.trim().isEmpty()) {
            prefs.edit().putString("ntfy_topic", topic.trim()).apply();
        }
    }

    @JavascriptInterface
    public String getAppVersionInfo() {
        try {
            android.content.pm.PackageInfo pi = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            int code = (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) ? (int) pi.getLongVersionCode() : pi.versionCode;
            return "{\"versionCode\":" + code + ",\"versionName\":\"" + escapeJson(pi.versionName) + "\",\"platform\":\"ANDROID_NATIVE\"}";
        } catch (Exception e) {
            return "{\"versionCode\":9,\"versionName\":\"4.1.9 (2026-12-14 17:55)\",\"platform\":\"ANDROID_NATIVE\"}";
        }
    }

    @JavascriptInterface
    public boolean canRequestPackageInstalls() {
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                return context.getPackageManager().canRequestPackageInstalls();
            }
            return true;
        } catch (Exception e) {
            return true;
        }
    }

    @JavascriptInterface
    public void openInstallPermissionSettings() {
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                android.content.Intent i = new android.content.Intent(
                        android.provider.Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                        android.net.Uri.parse("package:" + context.getPackageName()));
                i.addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK);
                context.startActivity(i);
            }
        } catch (Exception ignored) {
        }
    }

    private void emitApkProgress(final int pct, final String msg, final boolean done, final boolean ok) {
        if (webView == null) return;
        final String js = "window.App && App.onNativeApkUpdateProgress && App.onNativeApkUpdateProgress("
                + pct + ",\"" + escapeJson(msg) + "\"," + done + "," + ok + ");";
        CyberNetHelper.runMain(() -> {
            try {
                if (webView != null) webView.evaluateJavascript(js, null);
            } catch (Exception ignored) {}
        });
    }

    @JavascriptInterface
    public void downloadAndInstallApk(final String apkUrl) {
        if (apkUrl == null || (!apkUrl.startsWith("https://") && !apkUrl.startsWith("http://"))) {
            emitApkProgress(0, "Invalid APK server URL", true, false);
            return;
        }
        emitApkProgress(2, "Preparing Internet route & downloading APK...", false, true);
        CyberNetHelper.runBg(() -> {
            java.net.HttpURLConnection conn = null;
            try {
                // Temporarily release SoftAP bind so APK downloads cleanly over router Wi-Fi / Mobile Data
                CyberNetHelper.bindToLocalWifi(context, false);
                java.io.File updDir = new java.io.File(context.getFilesDir(), "app_update");
                if (!updDir.exists()) updDir.mkdirs();
                java.io.File outFile = new java.io.File(updDir, ApkUpdateProvider.APK_FILENAME);
                java.io.File tmpFile = new java.io.File(updDir, "CyberRelay-Update.tmp");

                String curUrl = apkUrl.trim();
                for (int hops = 0; hops < 6; hops++) {
                    java.net.URL u = new java.net.URL(curUrl);
                    conn = (java.net.HttpURLConnection) u.openConnection();
                    conn.setConnectTimeout(12000);
                    conn.setReadTimeout(20000);
                    conn.setInstanceFollowRedirects(false);
                    conn.setRequestProperty("User-Agent", "CyberRelay-Android-Updater/6");
                    int code = conn.getResponseCode();
                    if (code >= 300 && code < 400) {
                        String loc = conn.getHeaderField("Location");
                        conn.disconnect();
                        if (loc == null || loc.isEmpty()) throw new Exception("Empty redirect location");
                        curUrl = new java.net.URL(u, loc).toString();
                        continue;
                    }
                    if (code != 200) throw new Exception("HTTP " + code + " from server");
                    break;
                }

                long total = conn.getContentLengthLong();
                java.io.InputStream is = conn.getInputStream();
                java.io.FileOutputStream fos = new java.io.FileOutputStream(tmpFile);
                byte[] buf = new byte[8192];
                long got = 0;
                int lastPct = 5;
                int n;
                while ((n = is.read(buf)) != -1) {
                    fos.write(buf, 0, n);
                    got += n;
                    if (total > 0) {
                        int pct = (int) Math.min(96, 5 + (got * 90) / total);
                        if (pct >= lastPct + 5) {
                            lastPct = pct;
                            emitApkProgress(pct, "Downloading update (" + (got / 1024) + " / " + (total / 1024) + " KB)...", false, true);
                        }
                    }
                }
                fos.flush();
                fos.close();
                is.close();

                if (got < 50000) throw new Exception("Downloaded APK too small (" + got + " B)");
                java.io.FileInputStream fis = new java.io.FileInputStream(tmpFile);
                byte[] sig = new byte[2];
                int rSig = fis.read(sig);
                fis.close();
                if (rSig < 2 || sig[0] != 'P' || sig[1] != 'K') {
                    throw new Exception("Invalid APK archive signature (expected PK)");
                }
                if (outFile.exists()) outFile.delete();
                if (!tmpFile.renameTo(outFile)) throw new Exception("Failed to stage APK file");

                emitApkProgress(98, "APK verified (" + (got / 1024) + " KB). Launching installer...", false, true);
                final android.net.Uri apkUri = android.net.Uri.parse("content://" + ApkUpdateProvider.AUTHORITY + "/" + ApkUpdateProvider.APK_FILENAME);
                CyberNetHelper.runMain(() -> {
                    try {
                        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && !context.getPackageManager().canRequestPackageInstalls()) {
                            emitApkProgress(99, "Allow 'Install unknown apps' for CyberRelay, then tap Update again.", true, false);
                            openInstallPermissionSettings();
                            return;
                        }
                        android.content.Intent intent = new android.content.Intent(android.content.Intent.ACTION_INSTALL_PACKAGE);
                        intent.setDataAndType(apkUri, "application/vnd.android.package-archive");
                        intent.addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION | android.content.Intent.FLAG_ACTIVITY_NEW_TASK);
                        intent.putExtra(android.content.Intent.EXTRA_NOT_UNKNOWN_SOURCE, true);
                        intent.putExtra(android.content.Intent.EXTRA_RETURN_RESULT, true);
                        context.startActivity(intent);
                        emitApkProgress(100, "Installer opened! Tap Update/Install to upgrade directly.", true, true);
                    } catch (Exception ex1) {
                        try {
                            android.content.Intent fallback = new android.content.Intent(android.content.Intent.ACTION_VIEW);
                            fallback.setDataAndType(apkUri, "application/vnd.android.package-archive");
                            fallback.addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION | android.content.Intent.FLAG_ACTIVITY_NEW_TASK);
                            context.startActivity(fallback);
                            emitApkProgress(100, "Installer opened! Tap Install to complete upgrade.", true, true);
                        } catch (Exception ex2) {
                            emitApkProgress(0, "Installer launch failed: " + ex2.getMessage(), true, false);
                        }
                    }
                });
            } catch (Exception e) {
                emitApkProgress(0, "APK download error: " + e.getMessage(), true, false);
            } finally {
                if (conn != null) {
                    try { conn.disconnect(); } catch (Exception ignored) {}
                }
            }
        });
    }

    @JavascriptInterface
    public void setNativeTheme(final String themeName) {
        CyberNetHelper.runMain(() -> {
            try {
                boolean isLight = "light".equals(themeName) || "apple-liquid-white".equals(themeName);
                boolean isAppleWhite = "apple-liquid-white".equals(themeName);
                if (webView != null) {
                    webView.setBackgroundColor(isAppleWhite ? android.graphics.Color.TRANSPARENT : (isLight ? android.graphics.Color.parseColor("#F8FAFC") : android.graphics.Color.parseColor("#07090E")));
                }
                if (context instanceof android.app.Activity) {
                    android.app.Activity act = (android.app.Activity) context;
                    android.view.Window win = act.getWindow();
                    if (win != null) {
                        win.setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(isLight ? android.graphics.Color.parseColor("#F8FAFC") : android.graphics.Color.parseColor("#08090C")));
                        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.LOLLIPOP) {
                            win.setStatusBarColor(isLight ? android.graphics.Color.parseColor("#F1F5F9") : android.graphics.Color.parseColor("#08090C"));
                        }
                        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                            android.view.WindowInsetsController ctrl = win.getInsetsController();
                            if (ctrl != null) {
                                ctrl.setSystemBarsAppearance(isLight ? android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS : 0, android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS);
                            }
                        } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                            android.view.View decor = win.getDecorView();
                            if (decor != null) {
                                decor.setSystemUiVisibility(isLight ? android.view.View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR : 0);
                            }
                        }
                    }
                }
            } catch (Exception ignored) {
            }
        });
    }

    private String escapeJson(String s) {
        if (s == null) return "";
        return s.replace("\\", "\\\\")
                .replace("\"", "\\\"")
                .replace("\n", "\\n")
                .replace("\r", "\\r");
    }
}
