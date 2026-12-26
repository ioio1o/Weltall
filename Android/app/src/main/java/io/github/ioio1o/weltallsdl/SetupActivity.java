package io.github.ioio1o.weltallsdl;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

import org.libsdl.app.SDLActivity;

/** Before the game: asks for the storage its discs are read from, copies its content out of the package, then starts it. */
public class SetupActivity extends Activity {
    private boolean asked;

    @Override
    protected void onResume() {
        super.onResume();
        if (Environment.isExternalStorageManager()) {
            start();
        } else if (!asked) {
            asked = true;
            Toast.makeText(this, "Allow file access so Weltall can read your discs", Toast.LENGTH_LONG).show();
            startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                Uri.parse("package:" + getPackageName())));
        } else {
            finish();
        }
    }

    private void start() {
        new File(Environment.getExternalStorageDirectory(), "Weltall/Games").mkdirs();
        try {
            File content = new File(getFilesDir(), "content");
            copy("Story", content);
            copy("Examples", content);
        } catch (IOException e) {
            Toast.makeText(this, "Cannot copy the game's content: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
        startActivity(new Intent(this, SDLActivity.class));
        finish();
    }

    /** An asset folder lists what is in it; a file lists nothing. */
    private void copy(String path, File root) throws IOException {
        String[] names = getAssets().list(path);
        File target = new File(root, path);
        if (names != null && names.length > 0) {
            for (String name : names) {
                copy(path + "/" + name, root);
            }
            return;
        }
        target.getParentFile().mkdirs();
        try (InputStream in = getAssets().open(path); OutputStream out = new FileOutputStream(target)) {
            byte[] buffer = new byte[65536];
            for (int read; (read = in.read(buffer)) > 0; ) {
                out.write(buffer, 0, read);
            }
        }
    }
}
