/* org.lwjgl.opengl.NVVideoCaptureUtil, the Forge layer's stand-in [r4]: LWJGL's own, but for its peer info. LWJGL hands
 * its natives the current context's PeerInfo (the device context, or the X display and screen), which it keeps in
 * ContextGL - and there is no context of LWJGL's here (see GLContext): the context is the engine's, and the natives
 * (src/forge/forge_ext.c, n_vc_*) ask the window system for its device context or display themselves. Everything
 * else is LWJGL's: the extension's check first ("NV_video_capture is not supported" where the driver has none of
 * it), the buffers' checks, the natives' signatures. */
package org.lwjgl.opengl;

import java.nio.ByteBuffer;
import java.nio.IntBuffer;
import java.nio.LongBuffer;

import org.lwjgl.BufferChecks;
import org.lwjgl.LWJGLUtil;

public final class NVVideoCaptureUtil {
    private NVVideoCaptureUtil() {}

    private static void checkExtension() {
        if (LWJGLUtil.CHECKS && !GLContext.getCapabilities().GL_NV_video_capture)
            throw new IllegalStateException("NV_video_capture is not supported");
    }

    /** the natives find the engine's context's device context or display themselves */
    private static ByteBuffer getPeerInfo() { return null; }

    public static boolean glBindVideoCaptureDeviceNV(int video_slot, long device) {
        checkExtension();
        return nglBindVideoCaptureDeviceNV(getPeerInfo(), video_slot, device);
    }
    private static native boolean nglBindVideoCaptureDeviceNV(ByteBuffer peer_info, int video_slot, long device);

    public static int glEnumerateVideoCaptureDevicesNV(LongBuffer devices) {
        checkExtension();
        if (devices != null) BufferChecks.checkBuffer(devices, 1);
        return nglEnumerateVideoCaptureDevicesNV(getPeerInfo(), devices, devices == null ? 0 : devices.position());
    }
    private static native int nglEnumerateVideoCaptureDevicesNV(ByteBuffer peer_info, LongBuffer devices, int devices_position);

    public static boolean glLockVideoCaptureDeviceNV(long device) {
        checkExtension();
        return nglLockVideoCaptureDeviceNV(getPeerInfo(), device);
    }
    private static native boolean nglLockVideoCaptureDeviceNV(ByteBuffer peer_info, long device);

    public static boolean glQueryVideoCaptureDeviceNV(long device, int attribute, IntBuffer value) {
        checkExtension();
        BufferChecks.checkBuffer(value, 1);
        return nglQueryVideoCaptureDeviceNV(getPeerInfo(), device, attribute, value, value.position());
    }
    private static native boolean nglQueryVideoCaptureDeviceNV(ByteBuffer peer_info, long device, int attribute, IntBuffer value, int value_position);

    public static boolean glReleaseVideoCaptureDeviceNV(long device) {
        checkExtension();
        return nglReleaseVideoCaptureDeviceNV(getPeerInfo(), device);
    }
    private static native boolean nglReleaseVideoCaptureDeviceNV(ByteBuffer peer_info, long device);
}
