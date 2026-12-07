#include <QCoreApplication>
#include <QEventLoop>
#include <QString>
#include <QThread>
#include <QTimer>

import std;
import ToneFerry.Platform.Arch.SamplePlayback;

int main(int argc, char* argv[])
{
    QCoreApplication app{argc, argv};
    using namespace std::chrono_literals;
    using tone_ferry::platform::arch::SamplePlayback;
    using State = tone_ferry::platform::arch::SamplePlaybackState;
    std::vector<State> states;
    bool               messagesValid = true;
    std::atomic_bool   wrongThread   = false;
    const auto         record        = [&](State state, const std::string& message) {
        if (QThread::currentThread() != app.thread())
        {
            wrongThread.store(true);
            return false;
        }
        states.push_back(state);
        messagesValid = messagesValid && !message.empty() && QString::fromStdString(message).toStdString() == message;
        return true;
    };
    {
        SamplePlayback controller{record};
        controller.play();
        controller.play();
    }
    QCoreApplication::sendPostedEvents();
    if (states != std::vector{State::Decoding} || !messagesValid || wrongThread.load())
    {
        std::cerr << "Duplicate start or callback after controller teardown\n";
        return 1;
    }
    states.clear();
    /* No sample resource is linked: failure is asynchronous and never opens an audio device. */
    QEventLoop     loop;
    SamplePlayback controller{[&](State state, std::string message) {
        if (record(state, message) && (state == State::Failed || state == State::Finished))
            loop.quit();
    }};
    QTimer::singleShot(5s, &loop, &QEventLoop::quit);
    controller.play();
    loop.exec();
    if (states != std::vector{State::Decoding, State::Failed} || !messagesValid || wrongThread.load())
    {
        std::cerr << "Missing resource did not report decoding then failure on the owner thread\n";
        return 1;
    }
    return 0;
}
