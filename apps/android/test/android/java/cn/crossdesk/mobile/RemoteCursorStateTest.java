package cn.crossdesk.mobile;

import android.graphics.Bitmap;
import android.util.Base64;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import org.json.JSONObject;
import org.junit.Test;
import org.junit.runner.RunWith;
import java.io.ByteArrayOutputStream;
import static org.junit.Assert.*;

@RunWith(AndroidJUnit4.class)
public class RemoteCursorStateTest {
    private static JSONObject state(long seq, String id, int display, boolean update) throws Exception {
        return new JSONObject().put("seq", seq).put("shape", 7).put("visible", true)
                .put("render_mode", 1).put("image_id", id).put("position_valid", true)
                .put("position_update", update).put("display_id", display).put("x", .25).put("y", .75);
    }
    private static JSONObject image(String id) throws Exception {
        Bitmap bitmap = Bitmap.createBitmap(4, 8, Bitmap.Config.ARGB_8888);
        ByteArrayOutputStream png = new ByteArrayOutputStream();
        bitmap.compress(Bitmap.CompressFormat.PNG, 100, png);
        bitmap.recycle();
        return new JSONObject().put("image_id", id).put("encoding", "png").put("width", 4)
                .put("height", 8).put("hotspot_x", 2).put("hotspot_y", 3)
                .put("scale_factor", 2).put("data", Base64.encodeToString(png.toByteArray(), Base64.NO_WRAP));
    }

    @Test public void stateAndImageCanArriveInEitherOrder() throws Exception {
        RemoteCursorState cursor = new RemoteCursorState();
        String id = "18446744073709551615";
        RemoteCursorState.CursorImage bitmap = RemoteCursorState.decodeImage(image(id));
        assertNotNull(bitmap);
        assertTrue(cursor.receiveState(state(1, id, 0, true), 0));
        assertNull(cursor.currentImage());
        assertEquals(7, cursor.resolvedShape(0, true));
        assertTrue(cursor.receiveImage(id, bitmap));
        assertSame(bitmap, cursor.currentImage());
        assertFalse(cursor.receiveImage("2", bitmap));
        assertTrue(cursor.receiveState(state(2, "2", 0, false), 1));
        assertSame(bitmap, cursor.currentImage());
        assertFalse(cursor.receiveImage("2", null));
        assertSame(bitmap, cursor.currentImage());
    }

    @Test public void sequenceWrapAndShapeOnlyKeepLocalPrediction() throws Exception {
        RemoteCursorState cursor = new RemoteCursorState();
        assertTrue(cursor.receiveState(state(0xffffffffL, "0", 0, true), 0));
        cursor.noteInput(.9f, .8f, 100);
        assertTrue(cursor.receiveState(state(0, "0", 0, false), 101));
        assertEquals(.9f, cursor.x, .0001f);
        assertFalse(cursor.receiveState(state(0xffffffffL, "0", 0, true), 102));
        assertTrue(cursor.receiveState(state(1, "0", 0, true), 200));
        assertEquals(.9f, cursor.x, .0001f);
        assertTrue(cursor.receiveState(state(2, "0", 0, true), 401));
        assertEquals(.25f, cursor.x, .0001f);
    }

    @Test public void displaySwitchAndEmbeddedCursorDoNotDuplicate() throws Exception {
        RemoteCursorState cursor = new RemoteCursorState();
        cursor.receiveState(state(1, "0", 0, true), 0);
        assertTrue(cursor.onSelectedDisplay());
        cursor.selectDisplay(1);
        assertFalse(cursor.onSelectedDisplay());
        cursor.receiveState(state(2, "0", 1, true).put("render_mode", 2), 10);
        assertTrue(cursor.onSelectedDisplay());
        assertTrue(cursor.embedded());
        assertEquals(RemoteCursorState.NONE, cursor.resolvedShape(10, true));
        cursor.receiveState(state(3, "0", 1, false).put("render_mode", 4), 20);
        assertTrue(cursor.embedded());
    }

    @Test public void fifoEvictionIncludesFailedDecodesAndDoesNotTouchOnLookup() throws Exception {
        RemoteCursorState cursor = new RemoteCursorState();
        RemoteCursorState.CursorImage bitmap = RemoteCursorState.decodeImage(image("1"));
        assertNotNull(bitmap);
        cursor.receiveImage("1", bitmap);
        cursor.receiveState(state(1, "1", 0, true), 0);
        for (int i = 2; i <= 64; ++i) cursor.receiveImage(Integer.toString(i), null);
        assertSame(bitmap, cursor.currentImage());
        cursor.receiveImage("65", null);
        assertNull(cursor.currentImage());
    }

    @Test public void validatesPngAndScalesInHostLogicalCoordinates() throws Exception {
        JSONObject packet = image("1");
        RemoteCursorState.CursorImage bitmap = RemoteCursorState.decodeImage(packet);
        assertNotNull(bitmap);
        assertEquals(2, bitmap.hotspotX);
        assertEquals(3, bitmap.hotspotY);
        assertNull(RemoteCursorState.decodeImage(image("1").put("width", 5)));
        assertNull(RemoteCursorState.decodeImage(image("1").put("hotspot_x", 5)));
        assertNull(RemoteCursorState.decodeImage(image("1").put("data", "AAAA")));
        RemoteCursorState cursor = new RemoteCursorState();
        cursor.hostInfo(new JSONObject("{\"displays\":[{\"left\":-1920,\"right\":0,\"top\":0,\"bottom\":1080}]}"));
        RemoteViewport viewport = new RemoteViewport();
        viewport.fit(960, 540, 1280, 720);
        assertEquals(.25f, cursor.bitmapScale(viewport, 1280, 720, bitmap), .0001f);
        viewport.zoomBy(2, 480, 270);
        assertEquals(.5f, cursor.bitmapScale(viewport, 1280, 720, bitmap), .0001f);
    }

    @Test public void missingPointingDeviceFallsBackOnlyAfterInput() throws Exception {
        RemoteCursorState cursor = new RemoteCursorState();
        cursor.receiveState(state(1, "0", 0, true).put("visible", false)
                .put("render_mode", 3).put("hidden_reason", 3), 0);
        assertEquals(RemoteCursorState.NONE, cursor.resolvedShape(0, true));
        cursor.noteInput(.3f, .4f, 10);
        assertEquals(RemoteCursorState.ARROW, cursor.resolvedShape(11, true));
        assertEquals(RemoteCursorState.NONE, cursor.resolvedShape(11, false));
    }
}
