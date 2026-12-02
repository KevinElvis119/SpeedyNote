package org.speedynote.app;

import android.app.Activity;
import android.content.ContentResolver;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.util.Log;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Save exported files to a user-chosen local location through the Storage
 * Access Framework (SAF).
 *
 * <p>Before this helper, Android exports went straight to the system share
 * sheet. The share sheet is still available, but the export flow now also lets
 * the user keep the file on the device without opening another app:
 *
 * <ul>
 *   <li>{@link #saveFile} lets the user pick a filename and folder for a single
 *       export (PDF or .snbx) via ACTION_CREATE_DOCUMENT.</li>
 *   <li>{@link #saveFilesToFolder} asks for one folder via
 *       ACTION_OPEN_DOCUMENT_TREE and copies every produced file into it, which
 *       is what batch export needs.</li>
 * </ul>
 *
 * <p>The Activity forwards its onActivityResult here before falling back to
 * Qt. Request codes are distinct from PdfFileHelper (9001) and ImportHelper
 * (9002).
 */
public final class SaveHelper {
    private static final String TAG = "SaveHelper";

    private static final int REQUEST_SAVE_FILE = 9011;
    private static final int REQUEST_SAVE_FOLDER = 9012;

    private static final int COPY_BUFFER_BYTES = 64 * 1024;

    /** Pending single-file export. */
    private static String sSourcePath;

    /** Pending batch export. */
    private static String[] sSourcePaths;
    private static String[] sMimeTypes;

    private SaveHelper() {
    }

    /**
     * Ask the user where to save one exported file.
     *
     * @param activity      current Activity (for the SAF picker and Toast)
     * @param sourcePath    absolute path of the already-exported temporary file
     * @param mimeType      MIME type of the file ("application/pdf", "application/octet-stream")
     * @param suggestedName filename shown in the save dialog
     */
    public static void saveFile(Activity activity, String sourcePath, String mimeType,
                                String suggestedName) {
        if (activity == null) {
            Log.e(TAG, "saveFile: Activity is null");
            return;
        }
        if (sourcePath == null || sourcePath.isEmpty()) {
            Log.e(TAG, "saveFile: source path is null or empty");
            return;
        }
        File source = new File(sourcePath);
        if (!source.exists()) {
            Log.e(TAG, "saveFile: source file does not exist: " + sourcePath);
            toast(activity, "File no longer exists, nothing was saved");
            return;
        }

        sSourcePath = sourcePath;

        final String type = (mimeType == null || mimeType.isEmpty())
                ? "application/octet-stream" : mimeType;
        final String title = (suggestedName == null || suggestedName.isEmpty())
                ? source.getName() : suggestedName;

        Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType(type);
        intent.putExtra(Intent.EXTRA_TITLE, title);

        try {
            activity.startActivityForResult(intent, REQUEST_SAVE_FILE);
        } catch (Exception e) {
            sSourcePath = null;
            Log.e(TAG, "saveFile: could not start save picker", e);
            toast(activity, "No file manager available to save the file");
        }
    }

    /**
     * Ask the user for a target folder and copy every exported file into it.
     *
     * @param activity    current Activity
     * @param sourcePaths absolute paths of the exported files
     * @param mimeTypes   one MIME type per path (may be null/empty entries)
     */
    public static void saveFilesToFolder(Activity activity, String[] sourcePaths,
                                         String[] mimeTypes) {
        if (activity == null) {
            Log.e(TAG, "saveFilesToFolder: Activity is null");
            return;
        }
        if (sourcePaths == null || sourcePaths.length == 0) {
            Log.e(TAG, "saveFilesToFolder: no files to save");
            return;
        }

        sSourcePaths = sourcePaths;
        sMimeTypes = mimeTypes;

        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION
                | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);

        try {
            activity.startActivityForResult(intent, REQUEST_SAVE_FOLDER);
        } catch (Exception e) {
            sSourcePaths = null;
            sMimeTypes = null;
            Log.e(TAG, "saveFilesToFolder: could not start folder picker", e);
            toast(activity, "No file manager available to save the files");
        }
    }

    /**
     * Handle the SAF result. Called from SpeedyNoteActivity.onActivityResult().
     *
     * @return true when the result belonged to this helper (including a
     *         cancelled picker), false for anything else.
     */
    public static boolean handleActivityResult(Activity activity, int requestCode,
                                               int resultCode, Intent data) {
        if (requestCode != REQUEST_SAVE_FILE && requestCode != REQUEST_SAVE_FOLDER) {
            return false;
        }
        if (activity == null) {
            Log.e(TAG, "handleActivityResult: Activity is null");
            return true;
        }

        if (resultCode != Activity.RESULT_OK || data == null || data.getData() == null) {
            if (requestCode == REQUEST_SAVE_FILE) {
                sSourcePath = null;
            } else {
                sSourcePaths = null;
                sMimeTypes = null;
            }
            Log.i(TAG, "handleActivityResult: save cancelled");
            toast(activity, "Cancelled, nothing was saved");
            return true;
        }

        final Uri target = data.getData();

        if (requestCode == REQUEST_SAVE_FILE) {
            final String sourcePath = sSourcePath;
            sSourcePath = null;
            if (sourcePath == null) {
                return true;
            }
            final boolean ok = copyToUri(activity, new File(sourcePath), target);
            final String savedName = displayName(activity, target);
            toast(activity, ok
                    ? "Saved " + (savedName.isEmpty() ? "file" : savedName)
                    : "Could not save the file");
            return true;
        }

        // Batch: copy every file into the chosen tree.
        final String[] paths = sSourcePaths;
        final String[] mimes = sMimeTypes;
        sSourcePaths = null;
        sMimeTypes = null;
        if (paths == null || paths.length == 0) {
            return true;
        }

        int saved = 0;
        for (int i = 0; i < paths.length; ++i) {
            if (paths[i] == null || paths[i].isEmpty()) {
                continue;
            }
            final File source = new File(paths[i]);
            if (!source.exists()) {
                continue;
            }
            final String mime = (mimes != null && i < mimes.length && mimes[i] != null
                    && !mimes[i].isEmpty())
                    ? mimes[i] : "application/octet-stream";
            final Uri document = createDocument(activity, target, mime, source.getName());
            if (document != null && copyToUri(activity, source, document)) {
                ++saved;
            }
        }

        final String folder = displayName(activity, target);
        toast(activity, saved == paths.length
                ? "Saved " + saved + " file(s) to " + (folder.isEmpty() ? "the selected folder" : folder)
                : "Saved " + saved + " of " + paths.length + " file(s)");
        return true;
    }

    // ---------------------------------------------------------------------
    // Helpers
    // ---------------------------------------------------------------------

    private static Uri createDocument(Activity activity, Uri treeUri, String mimeType,
                                      String baseName) {
        final ContentResolver resolver = activity.getContentResolver();
        final int dot = baseName.lastIndexOf('.');
        final String stem = dot > 0 ? baseName.substring(0, dot) : baseName;
        final String extension = dot > 0 ? baseName.substring(dot) : "";

        for (int attempt = 0; attempt < 100; ++attempt) {
            final String name = attempt == 0
                    ? baseName
                    : stem + " (" + attempt + ")" + extension;
            try {
                final Uri document = DocumentsContract.createDocument(
                        resolver, treeUri, mimeType, name);
                if (document != null) {
                    return document;
                }
            } catch (Exception e) {
                Log.w(TAG, "createDocument failed for " + name, e);
            }
        }
        return null;
    }

    private static boolean copyToUri(Activity activity, File source, Uri target) {
        final ContentResolver resolver = activity.getContentResolver();
        try (InputStream in = new FileInputStream(source);
             OutputStream out = resolver.openOutputStream(target, "w")) {
            if (out == null) {
                Log.e(TAG, "copyToUri: openOutputStream returned null");
                return false;
            }
            final byte[] buffer = new byte[COPY_BUFFER_BYTES];
            int read;
            while ((read = in.read(buffer)) > 0) {
                out.write(buffer, 0, read);
            }
            out.flush();
            Log.i(TAG, "copyToUri: saved " + source.getName() + " (" + source.length() + " bytes)");
            return true;
        } catch (Exception e) {
            Log.e(TAG, "copyToUri failed for " + source.getAbsolutePath(), e);
            return false;
        }
    }

    private static String displayName(Activity activity, Uri uri) {
        if (uri == null) {
            return "";
        }
        try (Cursor cursor = activity.getContentResolver().query(
                uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) {
                final int index = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (index >= 0) {
                    final String name = cursor.getString(index);
                    if (name != null && !name.isEmpty()) {
                        return name;
                    }
                }
            }
        } catch (Exception e) {
            Log.w(TAG, "displayName failed", e);
        }
        final String segment = uri.getLastPathSegment();
        return segment == null ? "" : segment;
    }

    private static void toast(final Activity activity, final String message) {
        if (activity == null) {
            return;
        }
        activity.runOnUiThread(() ->
                Toast.makeText(activity, message, Toast.LENGTH_LONG).show());
    }
}
