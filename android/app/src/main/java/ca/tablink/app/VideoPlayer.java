package ca.tablink.app;

import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Build;
import android.util.Log;
import android.view.Surface;

import java.nio.ByteBuffer;

/** Decodes the host's H.264 stream straight onto a Surface with the hardware decoder. */
final class VideoPlayer {
    interface KeyRequester { void requestKey(); }

    private static final String TAG = "TabLink";
    private final Surface surface;
    private final KeyRequester keys;
    private MediaCodec codec;
    private Thread outputThread;
    private volatile boolean running;
    private boolean waitingForKey = true;
    private int width, height;

    volatile int framesShown;
    volatile int framesDropped;

    VideoPlayer(Surface surface, KeyRequester keys) {
        this.surface = surface;
        this.keys = keys;
    }

    synchronized void configure(int w, int h) {
        if (codec != null && w == width && h == height) return;
        release();
        width = w;
        height = h;
        try {
            MediaFormat f = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, w, h);
            f.setInteger(MediaFormat.KEY_LOW_LATENCY, 1);
            f.setInteger(MediaFormat.KEY_PRIORITY, 0);  // real-time
            f.setInteger(MediaFormat.KEY_OPERATING_RATE, Short.MAX_VALUE);
            f.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, w * h);
            if (Build.VERSION.SDK_INT >= 33) f.setInteger("vendor.qti-ext-dec-low-latency.enable", 1);
            codec = MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_VIDEO_AVC);
            codec.configure(f, surface, null, 0);
            codec.start();
        } catch (Exception e) {
            Log.e(TAG, "decoder setup failed", e);
            codec = null;
            return;
        }
        running = true;
        waitingForKey = true;
        final MediaCodec c = codec;
        outputThread = new Thread(() -> drain(c), "tablink-video-out");
        outputThread.setPriority(Thread.MAX_PRIORITY);
        outputThread.start();
        keys.requestKey();
    }

    /** Called on the network thread for each video message: [1][key][ts:8][annexb...] */
    synchronized void feed(byte[] msg, int len) {
        if (codec == null || len <= 10) return;
        boolean key = msg[1] == 1;
        long tsUs = 0;
        for (int i = 9; i >= 2; i--) tsUs = (tsUs << 8) | (msg[i] & 0xFF);
        if (waitingForKey && !key) return;
        try {
            int idx = codec.dequeueInputBuffer(key ? 50_000 : 4_000);
            if (idx < 0) {
                // Decoder is behind: skip ahead to the next keyframe rather than build up lag.
                framesDropped++;
                waitingForKey = true;
                keys.requestKey();
                return;
            }
            ByteBuffer in = codec.getInputBuffer(idx);
            if (in == null || in.capacity() < len - 10) {
                codec.queueInputBuffer(idx, 0, 0, tsUs, 0);
                waitingForKey = true;
                keys.requestKey();
                return;
            }
            in.clear();
            in.put(msg, 10, len - 10);
            codec.queueInputBuffer(idx, 0, len - 10, tsUs, key ? MediaCodec.BUFFER_FLAG_KEY_FRAME : 0);
            waitingForKey = false;
        } catch (Exception e) {
            Log.w(TAG, "decode error, resetting", e);
            int w = width, h = height;
            release();
            configure(w, h);
        }
    }

    private void drain(MediaCodec c) {
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        while (running) {
            try {
                int idx = c.dequeueOutputBuffer(info, 20_000);
                if (idx >= 0) {
                    c.releaseOutputBuffer(idx, true);
                    framesShown++;
                }
            } catch (Exception e) {
                break;
            }
        }
    }

    synchronized void release() {
        running = false;
        if (outputThread != null) {
            try { outputThread.join(200); } catch (InterruptedException ignored) { }
            outputThread = null;
        }
        if (codec != null) {
            try { codec.stop(); } catch (Exception ignored) { }
            try { codec.release(); } catch (Exception ignored) { }
            codec = null;
        }
        width = height = 0;
    }
}
