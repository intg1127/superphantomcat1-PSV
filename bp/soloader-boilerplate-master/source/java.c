#include <falso_jni/FalsoJNI.h>
#include <falso_jni/FalsoJNI_Impl.h>
#include <falso_jni/FalsoJNI_Logger.h>

/*
 * JNI Methods
*/

static jobject m_writable_path(jmethodID id, va_list args) {
    (void)id; (void)args;
    extern JNIEnv jni;
    return jni->NewStringUTF(&jni, "ux0:data/supercat/");
}

static jobject m_current_language(jmethodID id, va_list args) {
    (void)id; (void)args;
    extern JNIEnv jni;
    return jni->NewStringUTF(&jni, "zh");
}

static jobject m_any_object(jmethodID id, va_list args) {
    (void)args;
    return (jobject)(uintptr_t)(0x2200 + (int)id);
}

static jint m_sdk_version(jmethodID id, va_list args) {
    (void)id; (void)args;
    return 19;   /* Android 4.4 KitKat: what this engine expects */
}

static void m_set_animation_interval(jmethodID id, va_list args) {
    (void)id; (void)args;
}

NameToMethodID nameToMethodId[] = {
    { 1, "getCocos2dxWritablePath", METHOD_TYPE_OBJECT },
    { 2, "setAnimationInterval",    METHOD_TYPE_VOID },
    { 3, "loadClass",               METHOD_TYPE_OBJECT },
    { 4, "getClassLoader",          METHOD_TYPE_OBJECT },
    { 5, "getName",                 METHOD_TYPE_OBJECT },
    { 6, "getApplicationContext",   METHOD_TYPE_OBJECT },
    { 7, "getCurrentLanguage",     METHOD_TYPE_OBJECT },
    { 8, "getSDKVersion",           METHOD_TYPE_INT },
    /* getSDKVersion intentionally absent: it made the engine wait on audio */
};

MethodsBoolean methodsBoolean[] = {};
MethodsByte methodsByte[] = {};
MethodsChar methodsChar[] = {};
MethodsDouble methodsDouble[] = {};
MethodsFloat methodsFloat[] = {};
MethodsInt methodsInt[] = { { 8, m_sdk_version }, };
MethodsLong methodsLong[] = {};
MethodsObject methodsObject[] = {
		{ 1, m_writable_path },
		{ 3, m_any_object },
		{ 4, m_any_object },
		{ 5, m_any_object },
		{ 6, m_any_object },
		{ 7, m_current_language },
};
MethodsShort methodsShort[] = {};
MethodsVoid methodsVoid[] = {
		{ 2, m_set_animation_interval },
};

/*
 * JNI Fields
*/

// System-wide constant that applications sometimes request
// https://developer.android.com/reference/android/content/Context.html#WINDOW_SERVICE
char WINDOW_SERVICE[] = "window";

// System-wide constant that's often used to determine Android version
// https://developer.android.com/reference/android/os/Build.VERSION.html#SDK_INT
// Possible values: https://developer.android.com/reference/android/os/Build.VERSION_CODES
const int SDK_INT = 19; // Android 4.4 / KitKat

NameToFieldID nameToFieldId[] = {
		{ 0, "WINDOW_SERVICE", FIELD_TYPE_OBJECT }, 
		{ 1, "SDK_INT", FIELD_TYPE_INT },
};

FieldsBoolean fieldsBoolean[] = {};
FieldsByte fieldsByte[] = {};
FieldsChar fieldsChar[] = {};
FieldsDouble fieldsDouble[] = {};
FieldsFloat fieldsFloat[] = {};
FieldsInt fieldsInt[] = {
		{ 1, SDK_INT },
};
FieldsObject fieldsObject[] = {
		{ 0, WINDOW_SERVICE },
};
FieldsLong fieldsLong[] = {};
FieldsShort fieldsShort[] = {};

__FALSOJNI_IMPL_CONTAINER_SIZES
