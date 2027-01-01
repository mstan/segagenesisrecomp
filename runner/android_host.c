#include "android_host.h"
#if defined(__ANDROID__)
#include <jni.h>
#include <recomp_platform.h>
#include <stdio.h>
#include <string.h>
#include "sdl_compat.h"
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

void genesis_android_register_document_picker(void)
{
    launcher_set_android_open_file_picker(rp_pick_file);
}
#endif

unsigned genesis_android_fullscreen_flags(unsigned requested)
{
    return rp_window_flags(requested);
}

#else
unsigned genesis_android_fullscreen_flags(unsigned requested) { return requested; }
#endif
