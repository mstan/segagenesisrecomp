#include "android_host.h"
#if defined(__ANDROID__)
#include <jni.h>
#include <stdio.h>
#include <string.h>
#include <SDL2/SDL.h>
int genesis_android_import(const char *const *args,size_t count,char *error,size_t capacity)
{
    JNIEnv *env=(JNIEnv *)SDL_AndroidGetJNIEnv();
    if(!env || (*env)->PushLocalFrame(env,12)<0) {
        snprintf(error,capacity,"The app's import converter is unavailable.");
        return 0;
    }
    int success=0;
    snprintf(error,capacity,"The app's import converter is unavailable.");
    jobject activity=(jobject)SDL_AndroidGetActivity();
    if(!activity)goto done;
    jclass activity_class=(*env)->GetObjectClass(env,activity);
    jmethodID get_loader=activity_class?(*env)->GetMethodID(env,activity_class,"getClassLoader","()Ljava/lang/ClassLoader;"):NULL;
    if(!get_loader)goto done;
    jobject loader=(*env)->CallObjectMethod(env,activity,get_loader);
    if(!loader || (*env)->ExceptionCheck(env))goto done;
    jclass loader_class=(*env)->GetObjectClass(env,loader);
    jmethodID load_class=loader_class?(*env)->GetMethodID(env,loader_class,"loadClass","(Ljava/lang/String;)Ljava/lang/Class;"):NULL;
    jstring name=(*env)->NewStringUTF(env,"org.genesisrecompiled.ContentImporter");
    if(!load_class || !name)goto done;
    jclass bridge=(jclass)(*env)->CallObjectMethod(env,loader,load_class,name);
    if(!bridge || (*env)->ExceptionCheck(env))goto done;
    jmethodID run=(*env)->GetStaticMethodID(env,bridge,"run","(Landroid/content/Context;[[B)[B");
    jclass bytes=(*env)->FindClass(env,"[B");
    if(!run || !bytes)goto done;
    jobjectArray argv=(*env)->NewObjectArray(env,(jsize)count,bytes,NULL);
    if(!argv)goto done;
    for(size_t i=0;i<count;++i) {
        jsize size=(jsize)strlen(args[i]);
        jbyteArray arg=(*env)->NewByteArray(env,size);
        if(!arg)goto done;
        (*env)->SetByteArrayRegion(env,arg,0,size,(const jbyte *)args[i]);
        (*env)->SetObjectArrayElement(env,argv,(jsize)i,arg);
        (*env)->DeleteLocalRef(env,arg);
        if((*env)->ExceptionCheck(env))goto done;
    }
    jbyteArray failure=(jbyteArray)(*env)->CallStaticObjectMethod(env,bridge,run,activity,argv);
    if((*env)->ExceptionCheck(env))goto done;
    if(failure && capacity>1) {
        size_t size=(size_t)(*env)->GetArrayLength(env,failure);
        if(size>=capacity)size=capacity-1;
        (*env)->GetByteArrayRegion(env,failure,0,(jsize)size,(jbyte *)error);
        error[size]=0;
    }
    success=!failure;
    if(success && capacity)error[0]=0;

done:
    if((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        success=0;
    }
    (*env)->PopLocalFrame(env,NULL);
    return success;
}

#if RECOMP_LAUNCHER
#include "common/launcher_files.h"

static int pick_android_document(const char *title, const char *const *patterns,
                                 int count, char *out, size_t out_cap)
{
    JNIEnv *env = (JNIEnv *)SDL_AndroidGetJNIEnv();
    if (!env) return -1;
    if ((*env)->PushLocalFrame(env, 8) < 0) return -1;

    int result = -1;
    jobject activity = (jobject)SDL_AndroidGetActivity();
    if (!activity) goto done;
    jclass cls = (*env)->GetObjectClass(env, activity);
    jmethodID pick = cls ? (*env)->GetMethodID(env, cls, "openDocument",
                                              "(Ljava/lang/String;[Ljava/lang/String;)[B") : NULL;
    if (!pick) goto done;

    jstring label = (*env)->NewStringUTF(env, title ? title : "Select file");
    jclass string = (*env)->FindClass(env, "java/lang/String");
    if (!label || !string) goto done;
    if (!patterns || count < 0) count = 0;
    jobjectArray filters = (*env)->NewObjectArray(env, count, string, NULL);
    if (!filters) goto done;
    for (int i = 0; i < count; ++i) {
        if (!patterns[i]) continue;
        jstring suffix = (*env)->NewStringUTF(env, patterns[i]);
        if (!suffix) goto done;
        (*env)->SetObjectArrayElement(env, filters, i, suffix);
        (*env)->DeleteLocalRef(env, suffix);
        if ((*env)->ExceptionCheck(env)) goto done;
    }
    jbyteArray selection = (jbyteArray)(*env)->CallObjectMethod(env, activity, pick, label, filters);
    if ((*env)->ExceptionCheck(env)) goto done;
    result = 0;
    if (selection) {
        const jsize size = (*env)->GetArrayLength(env, selection);
        if (size > 0 && (size_t)size < out_cap) {
            (*env)->GetByteArrayRegion(env, selection, 0, size, (jbyte *)out);
            out[size] = '\0';
            result = 1;
        }
    }

done:
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        result = -1;
    }
    (*env)->PopLocalFrame(env, NULL);
    return result;
}

void genesis_android_register_document_picker(void)
{
    launcher_set_android_open_file_picker(pick_android_document);
}
#endif
unsigned genesis_android_fullscreen_flags(unsigned requested)
{
    (void)requested;
    return SDL_WINDOW_FULLSCREEN_DESKTOP;
}
void genesis_android_set_gameplay(int available)
{
    static int previous = -1;
    available = !!available;
    if (available == previous) return;
    JNIEnv *env = (JNIEnv *)SDL_AndroidGetJNIEnv();
    jobject activity = (jobject)SDL_AndroidGetActivity();
    if (!env || !activity) return;
    jclass cls = (*env)->GetObjectClass(env, activity);
    jmethodID method = cls ? (*env)->GetMethodID(env, cls,
        "setTouchControlsAvailable", "(Z)V") : NULL;
    if (method) {
        (*env)->CallVoidMethod(env, activity, method, available ? JNI_TRUE : JNI_FALSE);
        previous = available;
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (cls) (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, activity);
}
#else
void genesis_android_set_gameplay(int available) { (void)available; }
unsigned genesis_android_fullscreen_flags(unsigned requested) { return requested; }
#endif
