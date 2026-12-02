#include "AndroidShareHelper.h"

#ifdef Q_OS_ANDROID

#include <QFileInfo>
#include <QJniObject>
#include <QJniEnvironment>
#include <QCoreApplication>
#include <QDebug>

namespace AndroidShareHelper {

void shareFile(const QString& filePath, const QString& mimeType, const QString& chooserTitle)
{
    if (filePath.isEmpty()) {
        qWarning() << "AndroidShareHelper::shareFile: Empty file path";
        return;
    }
    
    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid()) {
        qWarning() << "AndroidShareHelper::shareFile: Failed to get Android context";
        return;
    }
    
    QJniObject::callStaticMethod<void>(
        "org/speedynote/app/ShareHelper",
        "shareFileWithTitle",
        "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V",
        activity.object<jobject>(),
        QJniObject::fromString(filePath).object<jstring>(),
        QJniObject::fromString(mimeType).object<jstring>(),
        QJniObject::fromString(chooserTitle).object<jstring>()
    );
    
    QJniEnvironment env;
    if (env.checkAndClearExceptions()) {
        qWarning() << "AndroidShareHelper::shareFile: JNI exception occurred";
    }
}

void shareMultipleFiles(const QStringList& filePaths, const QString& mimeType, const QString& chooserTitle)
{
    if (filePaths.isEmpty()) {
        qWarning() << "AndroidShareHelper::shareMultipleFiles: Empty file list";
        return;
    }
    
    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid()) {
        qWarning() << "AndroidShareHelper::shareMultipleFiles: Failed to get Android context";
        return;
    }
    
    // Create Java String array
    QJniEnvironment env;
    jclass stringClass = env->FindClass("java/lang/String");
    if (!stringClass) {
        qWarning() << "AndroidShareHelper::shareMultipleFiles: Failed to find String class";
        return;
    }
    
    jobjectArray jFilePaths = env->NewObjectArray(filePaths.size(), stringClass, nullptr);
    
    for (int i = 0; i < filePaths.size(); ++i) {
        jstring jPath = env->NewStringUTF(filePaths.at(i).toUtf8().constData());
        env->SetObjectArrayElement(jFilePaths, i, jPath);
        env->DeleteLocalRef(jPath);
    }
    
    // Call Java method
    QJniObject::callStaticMethod<void>(
        "org/speedynote/app/ShareHelper",
        "shareMultipleFiles",
        "(Landroid/app/Activity;[Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V",
        activity.object<jobject>(),
        jFilePaths,
        QJniObject::fromString(mimeType).object<jstring>(),
        QJniObject::fromString(chooserTitle).object<jstring>()
    );
    
    // Clean up JNI local references
    env->DeleteLocalRef(jFilePaths);
    env->DeleteLocalRef(stringClass);
    
    if (env.checkAndClearExceptions()) {
        qWarning() << "AndroidShareHelper::shareMultipleFiles: JNI exception occurred";
    }
}

bool saveFileToLocal(const QString& filePath, const QString& mimeType,
                     const QString& suggestedName)
{
    if (filePath.isEmpty()) {
        qWarning() << "AndroidShareHelper::saveFileToLocal: Empty file path";
        return false;
    }
    if (!QFileInfo::exists(filePath)) {
        qWarning() << "AndroidShareHelper::saveFileToLocal: File does not exist:" << filePath;
        return false;
    }

    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid()) {
        qWarning() << "AndroidShareHelper::saveFileToLocal: Failed to get Android context";
        return false;
    }

    const QString name = suggestedName.isEmpty()
        ? QFileInfo(filePath).fileName() : suggestedName;

    QJniObject::callStaticMethod<void>(
        "org/speedynote/app/SaveHelper",
        "saveFile",
        "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V",
        activity.object<jobject>(),
        QJniObject::fromString(filePath).object<jstring>(),
        QJniObject::fromString(mimeType).object<jstring>(),
        QJniObject::fromString(name).object<jstring>()
    );

    QJniEnvironment env;
    if (env.checkAndClearExceptions()) {
        qWarning() << "AndroidShareHelper::saveFileToLocal: JNI exception occurred";
        return false;
    }
    return true;
}

bool saveFilesToLocal(const QStringList& filePaths, const QStringList& mimeTypes)
{
    if (filePaths.isEmpty()) {
        qWarning() << "AndroidShareHelper::saveFilesToLocal: Empty file list";
        return false;
    }

    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid()) {
        qWarning() << "AndroidShareHelper::saveFilesToLocal: Failed to get Android context";
        return false;
    }

    QJniEnvironment env;
    jclass stringClass = env->FindClass("java/lang/String");
    if (!stringClass) {
        qWarning() << "AndroidShareHelper::saveFilesToLocal: Failed to find String class";
        return false;
    }

    jobjectArray jFilePaths = env->NewObjectArray(filePaths.size(), stringClass, nullptr);
    jobjectArray jMimes = env->NewObjectArray(filePaths.size(), stringClass, nullptr);
    for (int i = 0; i < filePaths.size(); ++i) {
        jstring jPath = env->NewStringUTF(filePaths.at(i).toUtf8().constData());
        env->SetObjectArrayElement(jFilePaths, i, jPath);
        env->DeleteLocalRef(jPath);

        const QString mime = (i < mimeTypes.size() && !mimeTypes.at(i).isEmpty())
            ? mimeTypes.at(i) : QStringLiteral("application/octet-stream");
        jstring jMime = env->NewStringUTF(mime.toUtf8().constData());
        env->SetObjectArrayElement(jMimes, i, jMime);
        env->DeleteLocalRef(jMime);
    }

    QJniObject::callStaticMethod<void>(
        "org/speedynote/app/SaveHelper",
        "saveFilesToFolder",
        "(Landroid/app/Activity;[Ljava/lang/String;[Ljava/lang/String;)V",
        activity.object<jobject>(),
        jFilePaths,
        jMimes
    );

    env->DeleteLocalRef(jFilePaths);
    env->DeleteLocalRef(jMimes);
    env->DeleteLocalRef(stringClass);

    if (env.checkAndClearExceptions()) {
        qWarning() << "AndroidShareHelper::saveFilesToLocal: JNI exception occurred";
        return false;
    }
    return true;
}

bool isAvailable()
{
    return true;
}

} // namespace AndroidShareHelper

#else // !Q_OS_ANDROID

// Stub implementations for non-Android platforms

namespace AndroidShareHelper {

void shareFile(const QString& /*filePath*/, const QString& /*mimeType*/, const QString& /*chooserTitle*/)
{
    // No-op on non-Android
}

void shareMultipleFiles(const QStringList& /*filePaths*/, const QString& /*mimeType*/, const QString& /*chooserTitle*/)
{
    // No-op on non-Android
}

bool saveFileToLocal(const QString& /*filePath*/, const QString& /*mimeType*/,
                     const QString& /*suggestedName*/)
{
    return false;
}

bool saveFilesToLocal(const QStringList& /*filePaths*/, const QStringList& /*mimeTypes*/)
{
    return false;
}

bool isAvailable()
{
    return false;
}

} // namespace AndroidShareHelper

#endif // Q_OS_ANDROID
