package com.pateeerq.mhfu;

/** host/cloud_jni.c: what the cloud save writes goes through the game's own save keeper. */
final class CloudKeep implements CloudSave.Keep {
    @Override
    public String take(String root, String save, String[] names, byte[][] data, int[] when, boolean aside) {
        return put(root, save, names, data, when, aside);
    }
    @Override
    public String when(String root, String save) { return made(root, save); }

    static native String put(String root, String save, String[] names, byte[][] data, int[] when, boolean aside);
    static native String made(String root, String save);
}
