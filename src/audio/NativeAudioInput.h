#pragma once

#include "audio/Pcm16kConverter.h"

#include <QAudioDevice>
#include <QAudioSource>
#include <QIODevice>
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>

namespace monetvoice {

// The native input and its I/O object must be created, read and torn down on
// the same thread. Opening a Bluetooth endpoint may block for several seconds.
// All public calls and callbacks run on the owner's thread.
class NativeAudioInput final : public QObject {
public:
    enum class Mode { Pcm16k, Discard };

    std::function<void()> opened;
    std::function<void(QByteArray, qint64)> data;
    std::function<void(QString)> failed;
    std::function<void()> drained;

    ~NativeAudioInput() override {
        ++m_generation;
        m_thread.quit();
        m_thread.wait();
    }

    void start(const QAudioDevice& device, const QAudioFormat& format, Mode mode) {
        if (!m_worker) {
            m_worker = new Worker;
            m_worker->moveToThread(&m_thread);
            connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
            m_thread.setObjectName(QStringLiteral("MonetVoiceInput"));
            m_thread.start();
        }
        const auto generation = ++m_generation;
        QMetaObject::invokeMethod(m_worker, [this, device, format, mode, generation] {
            m_worker->close();
            if (generation != m_generation) return;
            m_worker->discard = mode == Mode::Discard;
            auto& source = m_worker->source;
            source = std::make_unique<QAudioSource>(device, format);
            source->setBufferSize(format.bytesForDuration(60000));
            m_worker->io = source->start();
            if (generation != m_generation) {
                m_worker->close();
                return;
            }
            if (!m_worker->io || source->error() != QAudio::NoError) {
                fail(generation, QStringLiteral("无法打开麦克风 (%1)，请检查设备和麦克风权限。").arg(device.description()));
                return;
            }
            connect(m_worker->io.data(), &QIODevice::readyRead, m_worker, [this, generation] {
                readAvailable(generation);
            }, Qt::QueuedConnection);
            connect(source.get(), &QAudioSource::stateChanged, m_worker, [this, generation](QAudio::State state) {
                if (generation == m_generation && state == QAudio::StoppedState && m_worker->source)
                    fail(generation, QStringLiteral("麦克风已停止工作，请检查连接并重新开启通话。"));
            }, Qt::QueuedConnection);
            QTimer::singleShot(6000, m_worker, [this, generation] {
                if (generation == m_generation && m_worker->source && !m_worker->received)
                    fail(generation, QStringLiteral("麦克风未返回音频，请检查设备连接和麦克风权限。"));
            });
            QMetaObject::invokeMethod(this, [this, generation] {
                if (generation == m_generation && opened) opened();
            }, Qt::QueuedConnection);
            readAvailable(generation);
        }, Qt::QueuedConnection);
    }

    void stop() {
        ++m_generation; // Invalidate even the events already queued on the UI thread.
        if (m_worker)
            QMetaObject::invokeMethod(m_worker, [this] { m_worker->close(); }, Qt::QueuedConnection);
    }

    // Manual completion drains pending samples before finalizing the utterance.
    void finish() {
        const auto generation = m_generation.load();
        QMetaObject::invokeMethod(m_worker, [this, generation] {
            if (generation != m_generation || !m_worker->source) return;
            readAvailable(generation);
            m_worker->close();
            QMetaObject::invokeMethod(this, [this, generation] {
                if (generation == m_generation && drained) drained();
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }

private:
    struct Worker : QObject {
        ~Worker() override { close(); }

        void close() {
            if (io) io->disconnect(this);
            io = nullptr;
            if (source) {
                source->disconnect(this);
                source->stop();
                source.reset();
            }
            converter.reset();
            received = false;
        }

        std::unique_ptr<QAudioSource> source;
        QPointer<QIODevice> io;
        Pcm16kConverter converter;
        bool received = false;
        bool discard = false;
    };

    // Both of these methods run only on the capture thread.
    void fail(quint64 generation, const QString& reason) {
        m_worker->close();
        QMetaObject::invokeMethod(this, [this, generation, reason] {
            if (generation == m_generation && failed) failed(reason);
        }, Qt::QueuedConnection);
    }

    void readAvailable(quint64 generation) {
        auto* io = m_worker->io.data();
        if (generation != m_generation || !io || m_worker->source->state() == QAudio::StoppedState) return;
        const auto available = io->bytesAvailable();
        if (available <= 0) return;
        QByteArray pcm;
        qint64 count;
        if (m_worker->discard) {
            count = io->skip(available);
        } else {
            const auto raw = io->read(available);
            count = raw.size();
            pcm = m_worker->converter.convert(raw, m_worker->source->format());
        }
        if (count <= 0) return;
        if (m_pending >= 200) {
            fail(generation, QStringLiteral("音频采集积压，请检查系统负载后重新开启通话。"));
            return;
        }
        m_worker->received = true;
        ++m_pending;
        QMetaObject::invokeMethod(this, [this, generation, pcm, count] {
            --m_pending;
            if (generation == m_generation && data) data(pcm, count);
        }, Qt::QueuedConnection);
    }

    std::atomic<quint64> m_generation{0};
    std::atomic<int> m_pending{0};
    QThread m_thread;
    Worker* m_worker = nullptr;
};

} // namespace monetvoice
