package com.gibox.tool;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;

/** UTF-8 paths cross JNI without modified UTF-8 or a second Java copy of the payload. */
final class ConversionIO {
    static { System.loadLibrary("gibox"); }
    private ConversionIO() {}
    static byte[] path(File f) { return f.getAbsolutePath().getBytes(StandardCharsets.UTF_8); }
    static native byte[][] expressionInputs(byte[] source);
    static native String expressionSelector(byte[] source);
    static native float expressionValue(byte[] source,float[] values);
    static native int pack(ByteBuffer[] streams,int[] params,int[] remap,byte[][] chunks,int[] indices,int offset);
    static native long open(byte[] path);
    static native boolean write(long handle,byte[] data,int length,int width,int offset);
    static native boolean indices(long handle,int[] data,int length);
    static native long finish(long handle,boolean close);
    static native boolean copy(byte[] src,byte[] dst,long handle,long start,long length);
    static native boolean cache(byte[] dir,byte[] publish,int[] metadata);
    static native boolean flip(byte[] cache,byte[] output,int[] metadata);
    static native void trim(byte[] root,long bytes);
    static native void texture(byte[] source,byte[] destination,int[] options,int[] metadata);
    static void copy(File src,File dst,long start,long length)throws IOException {
        if(!copy(path(src),path(dst),0,start,length))throw new IOException("写入失败："+dst);
    }
}
