#include "AndroidFullscreenHelper.h"

#include <QtGlobal>   // Q_OS_ANDROID must be defined before the guard below

#ifdef Q_OS_ANDROID

#include <QJniEnvironment>
#include <QJniObject>
#include <QDebug>

namespace AndroidFullscreenHelper {

void applyFullscreen(bool enabled)
{
    QJniObject::callStaticMethod<void>(
        "org/speedynote/app/SpeedyNoteActivity",
        "setFullscreen",
        "(Z)V",
        static_cast<jboolean>(enabled));

    QJniEnvironment env;
    if (env.checkAndClearExceptions()) {
        qWarning() << "AndroidFullscreenHelper::applyFullscreen: JNI exception occurred";
    }
}

} // namespace AndroidFullscreenHelper

#else // !Q_OS_ANDROID

namespace AndroidFullscreenHelper {

void applyFullscreen(bool /*enabled*/)
{
}

} // namespace AndroidFullscreenHelper

#endif // Q_OS_ANDROID
