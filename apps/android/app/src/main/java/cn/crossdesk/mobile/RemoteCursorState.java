package cn.crossdesk.mobile;

import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.util.Base64;
import org.json.JSONArray;
import org.json.JSONObject;
import java.util.LinkedHashMap;

/** Session-owned remote pointer presentation. Mutable state is confined to the main thread.
 * PNG decoding may run off-thread before the result is admitted to the FIFO cache.
 */
final class RemoteCursorState {
    static final int STATE_MESSAGE = 8, IMAGE_MESSAGE = 20;
    static final int LEGACY = 0, SEPARATE = 1, EMBEDDED = 2, HIDDEN = 3, UNKNOWN = 4;
    static final int ARROW = 0, NONE = 1;
    static final int CACHE_SIZE = 64, MAX_EDGE = 256, MAX_BASE64 = 64 * 1024;
    private static final long ECHO_MS = 300, STATE_TIMEOUT_MS = 1500;
    static final class CursorImage {
        final Bitmap bitmap;
        final int hotspotX, hotspotY;
        final float scaleFactor;
        CursorImage(Bitmap bitmap, int hotspotX, int hotspotY, float scaleFactor) {
            this.bitmap = bitmap; this.hotspotX = hotspotX; this.hotspotY = hotspotY;
            this.scaleFactor = scaleFactor;
        }
    }

    // Admission order must match the sender. A failed decode still consumes a slot.
    private final LinkedHashMap<String, CursorImage> images = new LinkedHashMap<>();
    boolean received, positionKnown, positionValid;
    int positionDisplay = -1, selectedDisplay;
    float x = .5f, y = .5f, offsetX, offsetY;
    long positionRevision;
    private int seq, mode = UNKNOWN, heldShape = ARROW, lastVisibleShape = ARROW, reason;
    private int lastGoodMode = UNKNOWN;
    private boolean visible, locatorEngaged, macLocatorAllowed = true;
    private long lastInput = -1, lastGoodAt = -1;
    private String imageId = "", platform = "";
    private int[] widths = new int[0], heights = new int[0];

    private static String id(String value) {
        try {
            long parsed = Long.parseUnsignedLong(value);
            return parsed == 0 ? "" : Long.toUnsignedString(parsed);
        } catch (NumberFormatException error) { return ""; }
    }

    static CursorImage decodeImage(JSONObject message) {
        int width = message.optInt("width"), height = message.optInt("height");
        int hx = message.optInt("hotspot_x", -1), hy = message.optInt("hotspot_y", -1);
        float scale = (float)message.optDouble("scale_factor", 1);
        String data = message.optString("data", "");
        if (id(message.optString("image_id", "")).isEmpty() || !"png".equals(message.optString("encoding"))
                || width < 1 || width > MAX_EDGE || height < 1 || height > MAX_EDGE
                || hx < 0 || hx > width || hy < 0 || hy > height
                || !Float.isFinite(scale) || scale <= 0 || data.isEmpty() || data.length() > MAX_BASE64) return null;
        try {
            byte[] bytes = Base64.decode(data, Base64.DEFAULT);
            // Check the PNG header, then check decoded bounds before allocating pixels.
            if (bytes.length < 24 || bytes[0] != (byte)0x89 || bytes[1] != 'P'
                    || bytes[2] != 'N' || bytes[3] != 'G' || bytes[4] != 13
                    || bytes[5] != 10 || bytes[6] != 26 || bytes[7] != 10) return null;
            BitmapFactory.Options options = new BitmapFactory.Options();
            options.inJustDecodeBounds = true;
            options.inScaled = false;
            BitmapFactory.decodeByteArray(bytes, 0, bytes.length, options);
            if (options.outWidth != width || options.outHeight != height
                    || !"image/png".equals(options.outMimeType)) return null;
            options.inJustDecodeBounds = false;
            options.inPreferredConfig = Bitmap.Config.ARGB_8888;
            Bitmap bitmap = BitmapFactory.decodeByteArray(bytes, 0, bytes.length, options);
            if (bitmap == null || bitmap.getWidth() != width || bitmap.getHeight() != height) return null;
            return new CursorImage(bitmap, hx, hy, scale);
        } catch (IllegalArgumentException error) { return null; }
    }

    boolean receiveImage(String rawId, CursorImage image) {
        String key = id(rawId);
        if (key.isEmpty() || images.containsKey(key)) return false;
        images.put(key, image);
        if (images.size() > CACHE_SIZE) images.remove(images.keySet().iterator().next());
        return key.equals(imageId);
    }

    CursorImage currentImage() {
        return visible && (mode == SEPARATE || mode == LEGACY) ? images.get(imageId) : null;
    }

    void hostInfo(JSONObject info) {
        platform = info.optString("platform", platform);
        JSONArray displays = info.optJSONArray("displays");
        if (displays == null) return;
        int size = Math.min(64, displays.length());
        widths = new int[size]; heights = new int[size];
        for (int i = 0; i < size; i++) {
            JSONObject d = displays.optJSONObject(i);
            if (d == null) continue;
            widths[i] = extent(d.optLong("right"), d.optLong("left"));
            heights[i] = extent(d.optLong("bottom"), d.optLong("top"));
        }
    }

    private static int extent(long end, long start) {
        double value = (double)end - start;
        return value > 0 && value <= Integer.MAX_VALUE ? (int)value : 0;
    }

    private int displayWidth(int fallback) {
        return selectedDisplay >= 0 && selectedDisplay < widths.length && widths[selectedDisplay] > 0
                ? widths[selectedDisplay] : fallback;
    }
    private int displayHeight(int fallback) {
        return selectedDisplay >= 0 && selectedDisplay < heights.length && heights[selectedDisplay] > 0
                ? heights[selectedDisplay] : fallback;
    }

    float bitmapScale(RemoteViewport viewport, int frameWidth, int frameHeight, CursorImage image) {
        return Math.min(viewport.width() / Math.max(1, displayWidth(frameWidth)),
                viewport.height() / Math.max(1, displayHeight(frameHeight))) / Math.max(.01f, image.scaleFactor);
    }

    void selectDisplay(int display) {
        if (selectedDisplay == display) return;
        selectedDisplay = display;
        ++positionRevision;
    }

    boolean onSelectedDisplay() {
        return positionValid && positionDisplay == selectedDisplay;
    }

    private static float clamp(float v) { return Math.max(0, Math.min(1, v)); }

    void noteInput(float px, float py, long now) {
        if (!Float.isFinite(px) || !Float.isFinite(py)) return;
        lastInput = now;
        x = clamp(px); y = clamp(py);
        positionKnown = positionValid = true;
        positionDisplay = selectedDisplay;
        ++positionRevision;
    }

    boolean receiveState(JSONObject state, long now) {
        long rawSeq = state.optLong("seq", -1);
        int shape = state.optInt("shape", -1);
        if (rawSeq < 0 || rawSeq > 0xffffffffL || shape < 0 || shape > 28) return false;
        int nextSeq = (int)rawSeq;
        if (received && nextSeq - seq <= 0) return false; // uint32 wrap-safe.
        int nextMode = state.optInt("render_mode", LEGACY);
        if (nextMode < LEGACY || nextMode > UNKNOWN) nextMode = LEGACY;
        float ox = (float)state.optDouble("visual_offset_x", 0);
        float oy = (float)state.optDouble("visual_offset_y", 0);
        if (!Float.isFinite(ox) || !Float.isFinite(oy)) return false;

        received = true; seq = nextSeq; mode = nextMode;
        visible = state.optBoolean("visible");
        reason = state.optInt("hidden_reason", 0);
        imageId = id(state.optString("image_id", ""));
        offsetX = Math.max(-1, Math.min(1, ox)); offsetY = Math.max(-1, Math.min(1, oy));
        if (mode != UNKNOWN) {
            lastGoodAt = now; lastGoodMode = mode;
            boolean separate = mode == SEPARATE || (mode == LEGACY && visible);
            heldShape = separate && visible ? shape : NONE;
            if (heldShape != NONE) {
                lastVisibleShape = heldShape;
                macLocatorAllowed = true;
            } else if (mode != HIDDEN || reason != 1) {
                macLocatorAllowed = false;
            }
            if (mode != HIDDEN || reason != 3) locatorEngaged = false;
        } else if (lastGoodAt < 0) {
            lastGoodAt = now;
        }

        // Shape-only messages intentionally contain old coordinates. Also ignore
        // feedback that was already in flight when the local pointer moved.
        if (state.optBoolean("position_update", true) && (lastInput < 0 || now - lastInput >= ECHO_MS)) {
            float px = (float)state.optDouble("x", .5), py = (float)state.optDouble("y", .5);
            positionKnown = true;
            positionValid = state.optBoolean("position_valid") && Float.isFinite(px) && Float.isFinite(py);
            positionDisplay = positionValid ? state.optInt("display_id", -1) : -1;
            if (positionValid) { x = clamp(px); y = clamp(py); }
            ++positionRevision;
        }
        return true;
    }

    int resolvedShape(long now, boolean allowLocalFallback) {
        if (!received) return ARROW;
        if (mode == EMBEDDED || (mode == UNKNOWN && lastGoodMode == EMBEDDED)) return NONE;
        if (mode == HIDDEN && reason == 1 && "macos".equals(platform)
                && macLocatorAllowed && allowLocalFallback) return lastVisibleShape;
        boolean recentInput = allowLocalFallback && lastInput >= 0 && now - lastInput < STATE_TIMEOUT_MS;
        if (mode == HIDDEN && reason == 2 && "windows".equals(platform) && recentInput) return ARROW;
        if (recentInput && ((mode == HIDDEN && reason == 3)
                || (lastGoodAt >= 0 && now - lastGoodAt >= STATE_TIMEOUT_MS))) locatorEngaged = true;
        if (allowLocalFallback && locatorEngaged) return lastVisibleShape;
        return heldShape;
    }

    long timeUntilExpiry(long now) {
        if (lastGoodAt < 0 || now - lastGoodAt >= STATE_TIMEOUT_MS) return 0;
        return lastGoodAt + STATE_TIMEOUT_MS - now;
    }

    boolean embedded() { return mode == EMBEDDED || (mode == UNKNOWN && lastGoodMode == EMBEDDED); }
}
