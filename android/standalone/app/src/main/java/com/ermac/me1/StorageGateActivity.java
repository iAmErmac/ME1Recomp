package com.ermac.me1;

import android.Manifest;
import android.content.res.AssetManager;
import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.lang.ref.WeakReference;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.FileAlreadyExistsException;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;

/** Grants storage access and checks the extracted game before SDL loads native code. */
public final class StorageGateActivity extends Activity {
    private static final int STORAGE_REQUEST = 1001;
    private static final File GAME_ROOT = new File(GameActivity.GAME_ROOT);
    private static final String SHADER_ASSET = "nfsmw_shaders.nfsp";
    private static final File SHADER_FILE = new File(GAME_ROOT, "userdata/nfsmw_shaders.nfsp");
    private static final AtomicBoolean SHADER_COPY_RUNNING = new AtomicBoolean();
    private static final ExecutorService SHADER_COPY_EXECUTOR = Executors.newSingleThreadExecutor();
    private static volatile String shaderCopyError;
    private static volatile WeakReference<StorageGateActivity> activeActivity = new WeakReference<>(null);

    private TextView message;
    private Button action;
    private boolean launching;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        int padding = (int) (24 * getResources().getDisplayMetrics().density + 0.5f);
        layout.setPadding(padding, padding, padding, padding);

        TextView title = new TextView(this);
        title.setText("Mass Effect 1");
        title.setTextSize(24);
        layout.addView(title, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        message = new TextView(this);
        message.setTextSize(16);
        layout.addView(message, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1));

        action = new Button(this);
        layout.addView(action, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        setContentView(layout);
        refreshState();
    }

    @Override
    protected void onResume() {
        super.onResume();
        activeActivity = new WeakReference<>(this);
        refreshState();
    }

    @Override
    protected void onPause() {
        StorageGateActivity active = activeActivity.get();
        if (active == this) {
            activeActivity = new WeakReference<>(null);
        }
        super.onPause();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == STORAGE_REQUEST) {
            refreshState();
        }
    }

    private void refreshState() {
        if (launching || message == null) {
            return;
        }
        if (!hasStorageAccess()) {
            boolean allFiles = Build.VERSION.SDK_INT >= Build.VERSION_CODES.R;
            String instructions = allFiles
                    ? "Open storage settings and enable Allow access to manage all files."
                    : "Allow file access when Android prompts you.";
            message.setText("Mass Effect needs storage access to read the game and write saves.\n\n"
                    + instructions + "\n\nGame location\n" + GAME_ROOT.getAbsolutePath());
            action.setText(allFiles ? "Open storage settings" : "Grant storage access");
            action.setOnClickListener(view -> requestStorageAccess());
            return;
        }

        List<String> missing = missingGameEntries();
        if (!missing.isEmpty()) {
            message.setText("Storage access is granted, but the extracted game is not ready.\n\n"
                    + "Copy these entries directly into:\n" + GAME_ROOT.getAbsolutePath() + "\n\n"
                    + "Missing or unreadable:\n" + String.join("\n", missing)
                    + "\n\nThen tap Retry.");
            action.setText("Retry");
            action.setOnClickListener(view -> refreshState());
            return;
        }

        if (!hasReadableShaderFile()) {
            if (!hasBundledShader()) {
                showShaderMissing();
                return;
            }
            if (SHADER_COPY_RUNNING.get()) {
                message.setText("Installing the bundled native shader library into:\n"
                        + SHADER_FILE.getAbsolutePath() + "\n\nPlease keep the app open.");
                action.setText("Installing...");
                action.setEnabled(false);
                action.setOnClickListener(null);
                return;
            }
            if (shaderCopyError != null) {
                message.setText("The bundled native shader library could not be installed.\n\n"
                        + shaderCopyError + "\n\nCheck storage access, then retry.");
                action.setText("Retry");
                action.setEnabled(true);
                action.setOnClickListener(view -> {
                    shaderCopyError = null;
                    refreshState();
                });
                return;
            }
            startShaderCopy();
            return;
        }

        launching = true;
        startActivity(new Intent(this, GameActivity.class));
        finish();
    }

    private boolean hasStorageAccess() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            return Environment.isExternalStorageManager();
        }
        return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE)
                == PackageManager.PERMISSION_GRANTED
                && checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE)
                == PackageManager.PERMISSION_GRANTED;
    }

    private List<String> missingGameEntries() {
        List<String> missing = new ArrayList<>();
        String[] requiredFiles = {"default.xex"};
        for (String name : requiredFiles) {
            File entry = new File(GAME_ROOT, name);
            if (!entry.isFile() || !entry.canRead()) {
                missing.add(name);
            }
        }
        String[] requiredDirectories = {"Layer0", "Layer1"};
        for (String name : requiredDirectories) {
            File entry = new File(GAME_ROOT, name);
            if (!entry.isDirectory() || !entry.canRead()) {
                missing.add(name + "/ (directory)");
            }
        }
        if (!hasReadableShaderFile() && !hasBundledShader()) {
            missing.add("userdata/nfsmw_shaders.nfsp (required by the native renderer)");
        }
        return missing;
    }

    private boolean hasReadableShaderFile() {
        return SHADER_FILE.isFile() && SHADER_FILE.canRead();
    }

    private boolean hasBundledShader() {
        try (InputStream ignored = getAssets().open(SHADER_ASSET)) {
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    private void showShaderMissing() {
        message.setText("The native renderer needs this file:\n"
                + SHADER_FILE.getAbsolutePath() + "\n\n"
                + "Provide it in the extracted game userdata, or install an APK built with the "
                + "optional bundled shader library, then tap Retry.");
        action.setText("Retry");
        action.setEnabled(true);
        action.setOnClickListener(view -> refreshState());
    }

    private void startShaderCopy() {
        if (!SHADER_COPY_RUNNING.compareAndSet(false, true)) {
            refreshState();
            return;
        }

        shaderCopyError = null;
        message.setText("Installing the bundled native shader library into:\n"
                + SHADER_FILE.getAbsolutePath() + "\n\nPlease keep the app open.");
        action.setText("Installing...");
        action.setEnabled(false);
        action.setOnClickListener(null);

        AssetManager assets = getAssets();
        SHADER_COPY_EXECUTOR.execute(() -> {
            shaderCopyError = copyBundledShader(assets);
            SHADER_COPY_RUNNING.set(false);
            StorageGateActivity active = activeActivity.get();
            if (active != null) {
                active.runOnUiThread(active::refreshState);
            }
        });
    }

    private static String copyBundledShader(AssetManager assets) {
        if (SHADER_FILE.exists()) {
            return SHADER_FILE.isFile() && SHADER_FILE.canRead()
                    ? null : "An existing shader path is not a readable file: " + SHADER_FILE;
        }

        File parent = SHADER_FILE.getParentFile();
        if (!parent.isDirectory() && !parent.mkdirs() && !parent.isDirectory()) {
            return "Cannot create shader directory: " + parent;
        }

        File temporary = new File(parent, SHADER_FILE.getName() + ".tmp");
        try {
            Files.deleteIfExists(temporary.toPath());
            try (InputStream input = assets.open(SHADER_ASSET);
                 OutputStream output = Files.newOutputStream(temporary.toPath(),
                         StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
                byte[] buffer = new byte[64 * 1024];
                int count;
                while ((count = input.read(buffer)) != -1) {
                    output.write(buffer, 0, count);
                }
            }

            if (SHADER_FILE.exists()) {
                return SHADER_FILE.isFile() && SHADER_FILE.canRead()
                        ? null : "An existing shader path is not a readable file: " + SHADER_FILE;
            }
            // The temporary file is in the same directory, so the final publication is one
            // atomic rename and never replaces a file created by another launch.
            Files.move(temporary.toPath(), SHADER_FILE.toPath(), StandardCopyOption.ATOMIC_MOVE);
            return null;
        } catch (FileAlreadyExistsException e) {
            return SHADER_FILE.isFile() && SHADER_FILE.canRead()
                    ? null : "The shader destination was created but is not readable: " + SHADER_FILE;
        } catch (AtomicMoveNotSupportedException e) {
            return "The storage filesystem does not support atomic shader publication: " + SHADER_FILE;
        } catch (IOException e) {
            return "Shader copy failed: " + e.getMessage();
        } finally {
            try {
                Files.deleteIfExists(temporary.toPath());
            } catch (IOException ignored) {
                // A leftover temporary file is harmless and is replaced on the next retry.
            }
        }
    }

    private void requestStorageAccess() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            Intent settings = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
            settings.setData(Uri.parse("package:" + getPackageName()));
            try {
                startActivity(settings);
            } catch (ActivityNotFoundException e) {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
            return;
        }
        requestPermissions(new String[] {
                Manifest.permission.READ_EXTERNAL_STORAGE,
                Manifest.permission.WRITE_EXTERNAL_STORAGE
        }, STORAGE_REQUEST);
    }
}
