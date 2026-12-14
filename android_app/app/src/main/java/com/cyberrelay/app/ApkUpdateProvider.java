package com.cyberrelay.app;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import java.io.File;
import java.io.FileNotFoundException;

/**
 * Dependency-free ContentProvider serving downloaded APK updates directly
 * to Android's package installer without requiring external storage or sharing.
 */
public class ApkUpdateProvider extends ContentProvider {
    public static final String AUTHORITY = "com.cyberrelay.app.apkprovider";
    public static final String APK_FILENAME = "CyberRelay-Update.apk";

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (getContext() == null) throw new FileNotFoundException("Missing context");
        File dir = new File(getContext().getFilesDir(), "app_update");
        File file = new File(dir, APK_FILENAME);
        if (!file.exists()) {
            throw new FileNotFoundException("APK update not found");
        }
        return ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override
    public String getType(Uri uri) {
        return "application/vnd.android.package-archive";
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        String[] cols = projection != null ? projection : new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        MatrixCursor cursor = new MatrixCursor(cols, 1);
        if (getContext() == null) return cursor;
        File file = new File(new File(getContext().getFilesDir(), "app_update"), APK_FILENAME);
        Object[] row = new Object[cols.length];
        for (int i = 0; i < cols.length; i++) {
            if (OpenableColumns.DISPLAY_NAME.equals(cols[i])) row[i] = APK_FILENAME;
            else if (OpenableColumns.SIZE.equals(cols[i])) row[i] = file.exists() ? file.length() : 0L;
        }
        cursor.addRow(row);
        return cursor;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) { return null; }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) { return 0; }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) { return 0; }
}
