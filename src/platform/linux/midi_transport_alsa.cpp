#include "midi_transport.hpp"

// Linux MidiTransport over the ALSA sequencer API.
//
// The sequencer (not raw /dev/snd/midiC*D*) is used because that is what
// desktop MIDI software (RtMidi, PipeWire's MIDI bridge, JACK a2j) talks to:
// several clients can subscribe to the same hardware port, so this works
// while a desktop session's audio server is also holding the device.
//
// Port naming follows RtMidi's Linux convention, "<client>:<port> <c>:<p>",
// e.g. "GP-5:GP-5 MIDI 1 24:0" -- the same strings OpenGP5's gp5tool.py
// sees -- so gp5_midi.cpp's name-based GP-5/GP-50 detection works unchanged.
//
// nativeId packs the sequencer address as (client << 16) | port, which
// stays within 32 bits (MidiDetection stores ids as unsigned int).

#include <alsa/asoundlib.h>
#include <poll.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ntc {
namespace {

std::uint64_t encodeAddress(int client, int port) {
    return (static_cast<std::uint64_t>(client & 0xFFFF) << 16) | static_cast<std::uint64_t>(port & 0xFFFF);
}
int addressClient(std::uint64_t id) { return static_cast<int>((id >> 16) & 0xFFFFu); }
int addressPort(std::uint64_t id) { return static_cast<int>(id & 0xFFFFu); }

std::string alsaError(const char* what, int err) {
    return std::string(what) + " failed: " + snd_strerror(err);
}

// alsa-lib prints its own diagnostics to stderr on every failed call (for
// example once per enumeration when /dev/snd/seq is missing). Silence those;
// failures are reported through this transport's own error strings instead.
void silentAlsaErrorHandler(const char*, int, const char*, int, const char*, ...) {}

void installQuietAlsaErrors() {
    static std::once_flag once;
    std::call_once(once, [] { snd_lib_error_set_handler(silentAlsaErrorHandler); });
}

// listInputs/listOutputs cannot return an error through MidiTransport, so
// explain an unusable sequencer once on stderr (stdout stays clean for --json).
void reportSequencerUnavailable(int err) {
    static std::once_flag once;
    std::call_once(once, [err] {
        std::fprintf(stderr,
            "namtoclo: cannot open the ALSA sequencer (%s). Check that the snd-seq kernel module is "
            "loaded and that you can access /dev/snd/seq (desktop sessions normally can; otherwise "
            "add yourself to the 'audio' group).\n", snd_strerror(err));
    });
}

// The kernel's sequencer MIDI driver splits a long incoming SysEx into
// several SND_SEQ_EVENT_SYSEX events. Reassemble them into complete
// 0xF0..0xF7 frames, delivered exactly once each (midi_transport.hpp's
// contract) -- same approach as the CoreMIDI transport.
class SysExReassembler {
public:
    void feed(const std::uint8_t* data, std::size_t size, const MidiMessageCallback& onMessage) {
        for (std::size_t i = 0; i < size; ++i) {
            const std::uint8_t byte = data[i];
            if (byte == 0xF0) {
                buffer_.clear();
                buffer_.push_back(byte);
            } else if (!buffer_.empty()) {
                buffer_.push_back(byte);
                if (byte == 0xF7) {
                    if (onMessage) onMessage(buffer_.data(), buffer_.size());
                    buffer_.clear();
                }
            }
        }
    }
    void reset() { buffer_.clear(); }

private:
    std::vector<std::uint8_t> buffer_;
};

class AlsaSeqTransport final : public MidiTransport {
public:
    AlsaSeqTransport() { installQuietAlsaErrors(); }
    ~AlsaSeqTransport() override { close(); }

    std::vector<MidiDeviceDescriptor> listInputs() override { return listPorts(/*inputs=*/true); }
    std::vector<MidiDeviceDescriptor> listOutputs() override { return listPorts(/*inputs=*/false); }

    bool openInput(const MidiDeviceDescriptor& device, MidiMessageCallback onMessage, std::string& error) override {
        closeInput();
        int err = snd_seq_open(&in_, "default", SND_SEQ_OPEN_INPUT, SND_SEQ_NONBLOCK);
        if (err < 0) { in_ = nullptr; error = alsaError("Opening the ALSA sequencer for input", err); return false; }
        snd_seq_set_client_name(in_, "NamToClo");
        // Room for bursts of device replies (catalogue reads) between polls.
        snd_seq_set_input_buffer_size(in_, 64 * 1024);

        inPort_ = snd_seq_create_simple_port(in_, "NamToClo In",
            SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (inPort_ < 0) { error = alsaError("Creating the ALSA input port", inPort_); closeInput(); return false; }

        sourceClient_ = addressClient(device.nativeId);
        err = snd_seq_connect_from(in_, inPort_, sourceClient_, addressPort(device.nativeId));
        if (err < 0) { error = alsaError(("Connecting from " + device.name).c_str(), err); closeInput(); return false; }

        onMessage_ = std::move(onMessage);
        reassembler_.reset();
        running_ = true;
        reader_ = std::thread([this] { readLoop(); });
        return true;
    }

    bool openOutput(const MidiDeviceDescriptor& device, std::string& error) override {
        closeOutput();
        int err = snd_seq_open(&out_, "default", SND_SEQ_OPEN_OUTPUT, 0);
        if (err < 0) { out_ = nullptr; error = alsaError("Opening the ALSA sequencer for output", err); return false; }
        snd_seq_set_client_name(out_, "NamToClo");
        snd_seq_set_output_buffer_size(out_, 64 * 1024);

        outPort_ = snd_seq_create_simple_port(out_, "NamToClo Out",
            SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (outPort_ < 0) { error = alsaError("Creating the ALSA output port", outPort_); closeOutput(); return false; }

        err = snd_seq_connect_to(out_, outPort_, addressClient(device.nativeId), addressPort(device.nativeId));
        if (err < 0) { error = alsaError(("Connecting to " + device.name).c_str(), err); closeOutput(); return false; }
        return true;
    }

    bool sendMessage(const std::vector<std::uint8_t>& bytes, std::string& error) override {
        if (!out_ || outPort_ < 0 || bytes.empty()) {
            error = "MIDI output is not open.";
            return false;
        }
        std::vector<std::uint8_t> copy(bytes); // snd_seq_ev_set_sysex takes a non-const pointer
        snd_seq_event_t ev;
        snd_seq_ev_clear(&ev);
        snd_seq_ev_set_source(&ev, outPort_);
        snd_seq_ev_set_subs(&ev);
        snd_seq_ev_set_direct(&ev);
        snd_seq_ev_set_sysex(&ev, static_cast<unsigned int>(copy.size()), copy.data());
        const int err = snd_seq_event_output_direct(out_, &ev);
        if (err < 0) {
            error = alsaError("Sending SysEx", err);
            return false;
        }
        // The sequencer hands the event to the kernel's USB-MIDI driver
        // immediately but does not report when it has left the wire; the
        // same 1 ms pacing as the CoreMIDI transport keeps frames spaced.
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return true;
    }

    void close() override {
        closeInput();
        closeOutput();
    }

private:
    static std::vector<MidiDeviceDescriptor> listPorts(bool inputs) {
        std::vector<MidiDeviceDescriptor> out;
        snd_seq_t* seq = nullptr;
        const int openErr = snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, 0);
        if (openErr < 0) {
            reportSequencerUnavailable(openErr);
            return out;
        }
        const int self = snd_seq_client_id(seq);

        snd_seq_client_info_t* clientInfo = nullptr;
        snd_seq_port_info_t* portInfo = nullptr;
        snd_seq_client_info_alloca(&clientInfo);
        snd_seq_port_info_alloca(&portInfo);

        const unsigned int needCaps = inputs
            ? (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)
            : (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE);

        snd_seq_client_info_set_client(clientInfo, -1);
        while (snd_seq_query_next_client(seq, clientInfo) >= 0) {
            const int client = snd_seq_client_info_get_client(clientInfo);
            if (client == self || client == SND_SEQ_CLIENT_SYSTEM) continue;
            const std::string clientName = snd_seq_client_info_get_name(clientInfo);

            snd_seq_port_info_set_client(portInfo, client);
            snd_seq_port_info_set_port(portInfo, -1);
            while (snd_seq_query_next_port(seq, portInfo) >= 0) {
                const unsigned int caps = snd_seq_port_info_get_capability(portInfo);
                if (caps & SND_SEQ_PORT_CAP_NO_EXPORT) continue;
                if ((caps & needCaps) != needCaps) continue;
                const unsigned int type = snd_seq_port_info_get_type(portInfo);
                if (!(type & (SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_SYNTH | SND_SEQ_PORT_TYPE_APPLICATION)))
                    continue;
                const int port = snd_seq_port_info_get_port(portInfo);
                MidiDeviceDescriptor d;
                d.name = clientName + ":" + snd_seq_port_info_get_name(portInfo)
                       + " " + std::to_string(client) + ":" + std::to_string(port);
                d.nativeId = encodeAddress(client, port);
                out.push_back(std::move(d));
            }
        }
        snd_seq_close(seq);
        return out;
    }

    void readLoop() {
        const int count = snd_seq_poll_descriptors_count(in_, POLLIN);
        std::vector<pollfd> fds(static_cast<std::size_t>(count > 0 ? count : 0));
        if (count > 0) snd_seq_poll_descriptors(in_, fds.data(), static_cast<unsigned int>(count), POLLIN);

        while (running_) {
            // Short timeout so close() can stop the thread promptly.
            if (fds.empty() || poll(fds.data(), fds.size(), 100) <= 0) {
                if (fds.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            for (;;) {
                snd_seq_event_t* ev = nullptr;
                const int res = snd_seq_event_input(in_, &ev);
                if (res == -EAGAIN) break;
                if (res == -ENOSPC) { reassembler_.reset(); continue; } // input overrun: drop any partial frame
                if (res < 0 || !ev) break;
                if (ev->type == SND_SEQ_EVENT_SYSEX && ev->source.client == sourceClient_) {
                    reassembler_.feed(static_cast<const std::uint8_t*>(ev->data.ext.ptr),
                                      ev->data.ext.len, onMessage_);
                }
            }
        }
    }

    void closeInput() {
        running_ = false;
        if (reader_.joinable()) reader_.join();
        if (in_) {
            snd_seq_close(in_); // also removes our port and its subscription
            in_ = nullptr;
        }
        inPort_ = -1;
        sourceClient_ = -1;
        onMessage_ = nullptr;
        reassembler_.reset();
    }

    void closeOutput() {
        if (out_) {
            snd_seq_close(out_);
            out_ = nullptr;
        }
        outPort_ = -1;
    }

    snd_seq_t* in_ = nullptr;
    snd_seq_t* out_ = nullptr;
    int inPort_ = -1;
    int outPort_ = -1;
    int sourceClient_ = -1;
    std::atomic<bool> running_{false};
    std::thread reader_;
    MidiMessageCallback onMessage_;
    SysExReassembler reassembler_;
};

} // namespace

std::unique_ptr<MidiTransport> createMidiTransport() {
    return std::make_unique<AlsaSeqTransport>();
}

} // namespace ntc
