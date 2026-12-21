#pragma once

#include <QDataStream>
#include <QSaveFile>
#include <QTemporaryFile>
#include <limits>
#include <memory>

namespace monetvoice {

// Keep short utterances in memory. Chapter-length playback spills into an
// auto-removed local file, so exporting WAV never needs a second full copy.
class PlaybackArchive {
public:
    explicit PlaybackArchive(qint64 threshold = 8 * 1024 * 1024) : m_threshold(threshold) {}
    void clear() {
        m_file.reset();
        m_pcm.clear();
        m_length = 0;
        m_failed = false;
    }
    void append(const QByteArray& bytes) {
        if (m_failed) return;
        if (!m_file && m_length + bytes.size() > m_threshold) {
            m_file = std::make_unique<QTemporaryFile>();
            if (!m_file->open() || m_file->write(m_pcm) != m_pcm.size()) {
                m_failed = true;
                return;
            }
            m_pcm.clear();
        }
        if (!m_file) m_pcm.append(bytes);
        else if (m_file->write(bytes) != bytes.size()) {
            m_failed = true;
            return;
        }
        m_length += bytes.size();
    }
    qint64 size() const { return m_length; }
    bool save(const QString& path, int rate) const {
        if (m_failed || !m_length || m_length > std::numeric_limits<quint32>::max() - 36) return false;
        QSaveFile out(path);
        if (!out.open(QIODevice::WriteOnly)) return false;
        QDataStream wav(&out);
        wav.setByteOrder(QDataStream::LittleEndian);
        wav.writeRawData("RIFF", 4);
        wav << quint32(m_length + 36);
        wav.writeRawData("WAVEfmt ", 8);
        wav << quint32(16) << quint16(1) << quint16(1) << quint32(rate) << quint32(rate * 2)
            << quint16(2) << quint16(16);
        wav.writeRawData("data", 4);
        wav << quint32(m_length);
        if (wav.status() != QDataStream::Ok) return false;
        if (!m_file) return out.write(m_pcm) == m_length && out.commit();
        if (!m_file->flush() || !m_file->seek(0)) return false;
        qint64 remaining = m_length;
        while (remaining > 0) {
            const auto bytes = m_file->read(qMin<qint64>(remaining, 65536));
            if (bytes.isEmpty() || out.write(bytes) != bytes.size()) break;
            remaining -= bytes.size();
        }
        return m_file->seek(m_length) && remaining == 0 && out.commit();
    }

private:
    std::unique_ptr<QTemporaryFile> m_file;
    QByteArray m_pcm;
    qint64 m_threshold;
    qint64 m_length = 0;
    bool m_failed = false;
};

} // namespace monetvoice
