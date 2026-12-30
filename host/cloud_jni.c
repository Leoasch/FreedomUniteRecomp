/* MHFU-Android -- the phone's cloud save (CloudSave.java) writes through savekeep.c. */
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "savekeep.h"

#define MOST 32

/* The save takes the place of the one in root, or only becomes a backup (`aside`). It was made at
 * `when` (year, month, day, hour, minute, second; null: not known). null when it worked, else why not. */
JNIEXPORT jstring JNICALL Java_com_pateeerq_mhfu_CloudKeep_put(JNIEnv *env, jclass cls, jstring root, jstring save, jobjectArray names,
                                                                jobjectArray data, jintArray when, jboolean aside) {
    (void)cls;
    mhfu_save_file f[MOST];
    jstring js[MOST];
    jbyteArray jb[MOST];
    char err[300] = "The save could not be written, so nothing was changed.";
    int n = 0, r = -1;
    const int all = (*env)->GetArrayLength(env, names);
    const char *ro = (*env)->GetStringUTFChars(env, root, NULL), *sa = (*env)->GetStringUTFChars(env, save, NULL);
    if (ro && sa && all <= MOST && (*env)->GetArrayLength(env, data) == all) {
        for (; n < all; n++) {
            js[n] = (jstring)(*env)->GetObjectArrayElement(env, names, n);
            jb[n] = (jbyteArray)(*env)->GetObjectArrayElement(env, data, n);
            f[n].name = js[n] ? (*env)->GetStringUTFChars(env, js[n], NULL) : NULL;
            f[n].data = jb[n] ? (*env)->GetByteArrayElements(env, jb[n], NULL) : NULL;
            f[n].size = jb[n] ? (size_t)(*env)->GetArrayLength(env, jb[n]) : 0;
            if (!f[n].name || !f[n].data) { n++; break; }
        }
        if (n == all && (!n || (f[n - 1].name && f[n - 1].data))) {
            mhfu_save_backup b = { 0 };
            const int known = when && (*env)->GetArrayLength(env, when) == 6;
            if (known) {
                jint w[6];
                (*env)->GetIntArrayRegion(env, when, 0, 6, w);
                b.year = w[0]; b.month = w[1]; b.day = w[2]; b.hour = w[3]; b.minute = w[4]; b.second = w[5];
            }
            if (!aside) r = mhfu_saves_take(ro, sa, f, n, known ? &b : NULL, err, sizeof err);
            else if (known) r = mhfu_saves_take_aside(ro, sa, f, n, &b);
        }
        for (int i = 0; i < n; i++) {
            if (f[i].name) (*env)->ReleaseStringUTFChars(env, js[i], f[i].name);
            if (f[i].data) (*env)->ReleaseByteArrayElements(env, jb[i], (jbyte *)f[i].data, JNI_ABORT);
        }
    }
    if (ro) (*env)->ReleaseStringUTFChars(env, root, ro);
    if (sa) (*env)->ReleaseStringUTFChars(env, save, sa);
    return r == 0 ? NULL : (*env)->NewStringUTF(env, err);
}

/* When the save there is now was made: "2026-12-28 17:40:05". null: there is none. */
JNIEXPORT jstring JNICALL Java_com_pateeerq_mhfu_CloudKeep_made(JNIEnv *env, jclass cls, jstring root, jstring save) {
    (void)cls;
    char t[80];
    mhfu_save_backup b = { 0 };
    int r = 0;
    const char *ro = (*env)->GetStringUTFChars(env, root, NULL), *sa = (*env)->GetStringUTFChars(env, save, NULL);
    if (ro && sa) r = mhfu_saves_current(ro, sa, &b);
    if (ro) (*env)->ReleaseStringUTFChars(env, root, ro);
    if (sa) (*env)->ReleaseStringUTFChars(env, save, sa);
    if (!r) return NULL;
    snprintf(t, sizeof t, "%04d-%02d-%02d %02d:%02d:%02d", b.year, b.month, b.day, b.hour, b.minute, b.second);
    return (*env)->NewStringUTF(env, t);
}
