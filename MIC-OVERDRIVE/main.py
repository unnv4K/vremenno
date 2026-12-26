import sys
import threading
import queue

import numpy as np
import sounddevice as sd
from echoff import AecCapture, AecConfig
from PySide6.QtCore import Qt, QTimer
from PySide6.QtWidgets import (
    QApplication, QMainWindow, QWidget, QVBoxLayout, QHBoxLayout,
    QLabel, QPushButton, QComboBox, QSlider, QGroupBox, QMessageBox
)

APP_VERSION = "0.2.0"
RATE = 48000
BLOCK = 480
VIRTUAL_HINTS = ("cable input", "vb-audio", "voicemeeter", "virtual")


class AudioRing:
    """Bounded mono float ring. Producer never waits for an audio callback."""
    def __init__(self, seconds=3):
        self.data = np.zeros(int(RATE * seconds), dtype=np.float32)
        self.write_pos = 0
        self.read_pos = 0
        self.lock = threading.Lock()
        self.overruns = 0
        self.underruns = 0

    def push(self, samples):
        samples = np.asarray(samples, dtype=np.float32).reshape(-1)
        if not len(samples):
            return
        with self.lock:
            cap = len(self.data)
            if len(samples) >= cap:
                self.data[:] = samples[-cap:]
                self.write_pos += len(samples)
                self.read_pos = self.write_pos - cap
                self.overruns += 1
                return
            overflow = self.write_pos + len(samples) - self.read_pos - cap
            if overflow > 0:
                self.read_pos += overflow
                self.overruns += 1
            p = self.write_pos % cap
            first = min(len(samples), cap - p)
            self.data[p:p + first] = samples[:first]
            if first < len(samples):
                self.data[:len(samples) - first] = samples[first:]
            self.write_pos += len(samples)

    def pop(self, count):
        out = np.zeros(count, dtype=np.float32)
        with self.lock:
            available = min(count, max(0, self.write_pos - self.read_pos))
            if available:
                p = self.read_pos % len(self.data)
                first = min(available, len(self.data) - p)
                out[:first] = self.data[p:p + first]
                if first < available:
                    out[first:available] = self.data[:available - first]
                self.read_pos += available
            if available < count:
                self.underruns += 1
        return out


class DelayedMonitor:
    def __init__(self, seconds=5):
        self.data = np.zeros(int(RATE * seconds), dtype=np.float32)
        self.write_pos = 0
        self.read_pos = 0
        self.delay_samples = int(RATE * 0.25)
        self.lock = threading.Lock()

    def push(self, samples):
        samples = np.asarray(samples, dtype=np.float32).reshape(-1)
        with self.lock:
            cap = len(self.data)
            p = self.write_pos % cap
            first = min(len(samples), cap - p)
            self.data[p:p + first] = samples[:first]
            if first < len(samples):
                self.data[:len(samples) - first] = samples[first:]
            self.write_pos += len(samples)

    def configure(self, delay_ms):
        with self.lock:
            self.delay_samples = int(RATE * delay_ms / 1000)
            self.read_pos = max(0, self.write_pos - self.delay_samples)

    def callback(self, outdata, frames):
        outdata.fill(0)
        with self.lock:
            safe_end = self.write_pos - self.delay_samples
            available = min(frames, max(0, safe_end - self.read_pos))
            if available:
                p = self.read_pos % len(self.data)
                first = min(available, len(self.data) - p)
                mono = np.empty(available, dtype=np.float32)
                mono[:first] = self.data[p:p + first]
                if first < available:
                    mono[first:] = self.data[:available - first]
                outdata[:available, 0] = mono
                if outdata.shape[1] > 1:
                    outdata[:available, 1] = mono
                self.read_pos += available


class AudioEngine:
    def __init__(self):
        self.capture = None
        self.output_stream = None
        self.monitor_stream = None
        self.output_fifo = AudioRing(seconds=2)
        self.monitor = DelayedMonitor()
        self.lock = threading.Lock()
        self.params = {"bass_db": 12.0, "drive": 0.18, "mix": 0.8, "output": 0.60}
        self.lp = 0.0
        self.running = False
        self.last_state = {}
        self.last_error = None
        self.frame_queue = queue.Queue(maxsize=100)
        self.worker_stop = threading.Event()
        self.worker = None
        self.dropped_frames = 0

    def set(self, key, value):
        with self.lock:
            self.params[key] = value

    def _process_frame(self, frame):
        # Echoff supplies timestamp-aligned 48 kHz mono frames processed by WebRTC AEC3.
        x = np.asarray(frame.microphone_clean, dtype=np.float32)
        if x.ndim != 1 or len(x) == 0:
            return
        with self.lock:
            p = dict(self.params)

        alpha = 1.0 - np.exp(-2.0 * np.pi * 130.0 / RATE)
        low = np.empty_like(x)
        state = self.lp
        for i in range(len(x)):
            state += alpha * (float(x[i]) - state)
            low[i] = state
        self.lp = state

        bass_gain = 10.0 ** (p["bass_db"] / 20.0) - 1.0
        eq = x + low * bass_gain
        drive = 1.0 + p["drive"] * 10.0
        saturated = np.tanh(eq * drive) / max(np.tanh(drive), 1e-6)
        y = eq * (1.0 - p["mix"]) + saturated * p["mix"]

        peak = float(np.max(np.abs(y))) if y.size else 0.0
        if peak > 0.90:
            y = y * (0.90 / peak)
        y = np.clip(y * p["output"] * 0.90, -0.90, 0.90).astype(np.float32)
        self.output_fifo.push(y)
        self.monitor.push(y)

    def _capture_event(self, event):
        # Echoff invokes this synchronously; do not block its pairing thread.
        return

    def _on_frame(self, frame):
        # Echoff's pairing thread must return quickly. Heavy DSP runs elsewhere.
        try:
            self.frame_queue.put_nowait(frame)
        except queue.Full:
            self.dropped_frames += 1

    def _worker_loop(self):
        while not self.worker_stop.is_set() or not self.frame_queue.empty():
            try:
                frame = self.frame_queue.get(timeout=0.1)
            except queue.Empty:
                continue
            try:
                self._process_frame(frame)
            except Exception as exc:
                self.last_error = f"Audio DSP failed: {exc}"
                self.worker_stop.set()
                break
            finally:
                self.frame_queue.task_done()

    def _output_callback(self, outdata, frames, time_info, status):
        mono = self.output_fifo.pop(frames)
        outdata[:] = 0
        outdata[:, 0] = mono
        if outdata.shape[1] > 1:
            outdata[:, 1] = mono

    def start(self, output_id):
        self.stop()
        self.output_fifo = AudioRing(seconds=2)
        self.monitor = DelayedMonitor()
        self.lp = 0.0
        self.last_error = None
        self.frame_queue = queue.Queue(maxsize=100)
        self.worker_stop.clear()
        self.dropped_frames = 0
        self.worker = threading.Thread(target=self._worker_loop, name="MicDSP", daemon=True)
        self.worker.start()

        # Echoff owns BOTH capture endpoints and aligns them by monotonic timestamps.
        # This replaces the previous hand-rolled NLMS + unsynchronized loopback.
        config = AecConfig(
            backend="windows",
            sample_rate=RATE,
            channels=1,
            noise_suppression=True,
            high_pass_filter=True,
            automatic_gain_control=False,
            stream_delay_ms=50,
            echo_path_warmup_s=7.5,
        )
        try:
            self.capture = AecCapture(
                config,
                on_frame=self._on_frame,
                on_event=self._capture_event,
                reference_device=None,
                microphone_device=None,
                console_diagnostics=True,
            )
            self.capture.start()
            self.output_stream = sd.OutputStream(
                device=output_id,
                samplerate=RATE,
                channels=2,
                dtype="float32",
                blocksize=BLOCK,
                callback=self._output_callback,
                latency="low",
            )
            self.output_stream.start()
        except Exception:
            if self.capture:
                try:
                    self.capture.stop()
                finally:
                    self.capture = None
            self.worker_stop.set()
            if self.worker and self.worker.is_alive():
                self.worker.join(timeout=2.0)
            self.worker = None
            raise
        self.running = True

    def start_monitor(self, output_id, delay_ms):
        self.stop_monitor()
        self.monitor.configure(delay_ms)
        self.monitor_stream = sd.OutputStream(
            device=output_id,
            samplerate=RATE,
            channels=2,
            dtype="float32",
            blocksize=BLOCK,
            callback=lambda out, frames, ti, st: self.monitor.callback(out, frames),
            latency="low",
        )
        self.monitor_stream.start()

    def stop_monitor(self):
        if self.monitor_stream:
            try:
                self.monitor_stream.stop()
                self.monitor_stream.close()
            finally:
                self.monitor_stream = None

    def status(self):
        if self.last_error:
            raise RuntimeError(self.last_error)
        if not self.capture:
            return {}
        try:
            self.capture.raise_if_failed()
            data = self.capture.status().to_dict()
            self.last_state = data
            return data
        except Exception as exc:
            self.last_error = str(exc)
            raise

    def stop(self):
        errors = []
        try:
            self.stop_monitor()
        except Exception as exc:
            errors.append(f"monitor: {exc}")

        # Stop capture first, then drain queued DSP frames before closing playback.
        if self.capture:
            capture, self.capture = self.capture, None
            try:
                capture.stop()
            except Exception as exc:
                errors.append(f"capture: {exc}")

        self.worker_stop.set()
        if self.worker and self.worker.is_alive():
            self.worker.join(timeout=3.0)
            if self.worker.is_alive():
                errors.append("DSP worker did not stop within 3 seconds")
        self.worker = None

        if self.output_stream:
            stream, self.output_stream = self.output_stream, None
            try:
                stream.stop()
            except Exception as exc:
                errors.append(f"output stop: {exc}")
            try:
                stream.close()
            except Exception as exc:
                errors.append(f"output close: {exc}")

        self.running = False
        if errors:
            raise RuntimeError("; ".join(errors))


class SliderRow(QWidget):
    def __init__(self, title, minimum, maximum, value, suffix="", changed=None):
        super().__init__()
        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 4, 0, 4)
        top = QHBoxLayout()
        top.addWidget(QLabel(title))
        self.value_label = QLabel(f"{value}{suffix}")
        self.value_label.setAlignment(Qt.AlignRight)
        top.addWidget(self.value_label)
        layout.addLayout(top)
        self.slider = QSlider(Qt.Horizontal)
        self.slider.setRange(minimum, maximum)
        self.slider.setValue(value)
        self.slider.valueChanged.connect(lambda v: self.value_label.setText(f"{v}{suffix}"))
        if changed:
            self.slider.valueChanged.connect(changed)
        layout.addWidget(self.slider)


class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.engine = AudioEngine()
        self.setWindowTitle("MIC OVERDRIVE")
        self.setMinimumWidth(590)
        root = QWidget()
        self.setCentralWidget(root)
        layout = QVBoxLayout(root)

        title = QLabel("MIC OVERDRIVE")
        title.setObjectName("title")
        layout.addWidget(title)
        subtitle = QLabel("BASS / SATURATION / WEBRTC AEC3")
        subtitle.setObjectName("subtitle")
        layout.addWidget(subtitle)

        try:
            devices = sd.query_devices()
        except Exception as exc:
            devices = []
            QMessageBox.warning(self, "Audio devices unavailable",
                                f"Не удалось получить список аудиоустройств: {exc}")
        self.outputs = [(i, d["name"]) for i, d in enumerate(devices)
                        if d["max_output_channels"] >= 2]
        self.virtual_box = QComboBox()
        self.monitor_box = QComboBox()
        for i, name in self.outputs:
            self.virtual_box.addItem(name, i)
            if not any(h in name.lower() for h in VIRTUAL_HINTS):
                self.monitor_box.addItem(name, i)
        for i, name in self.outputs:
            if "cable input" in name.lower() or "vb-audio" in name.lower():
                self.virtual_box.setCurrentIndex(self.virtual_box.findData(i))
                break

        route = QGroupBox("AUDIO ROUTING")
        rl = QVBoxLayout(route)
        rl.addWidget(QLabel("MICROPHONE + SYSTEM AUDIO: Windows default devices (WASAPI)"))
        rl.addWidget(QLabel("Set your physical microphone as the Windows default input."))
        rl.addWidget(QLabel("Processed microphone output — CABLE Input"))
        rl.addWidget(self.virtual_box)
        rl.addWidget(QLabel("BASS TEST output — headphones"))
        rl.addWidget(self.monitor_box)
        layout.addWidget(route)

        preset_row = QHBoxLayout()
        preset_row.addWidget(QLabel("PRESET"))
        self.preset = QComboBox()
        self.preset.addItems(["Custom", "BASS MONSTER", "CLIPPED RADIO", "DIRTY VOICE", "Clean"])
        self.preset.currentTextChanged.connect(self.apply_preset)
        preset_row.addWidget(self.preset, 1)
        layout.addLayout(preset_row)

        self.bass = SliderRow("BASS BOOST", 0, 18, 12, " dB",
                              lambda v: self.engine.set("bass_db", float(v)))
        self.drive = SliderRow("SATURATION", 0, 100, 18, "%",
                               lambda v: self.engine.set("drive", v / 100))
        self.mix = SliderRow("EFFECT MIX", 0, 100, 80, "%",
                             lambda v: self.engine.set("mix", v / 100))
        self.output = SliderRow("OUTPUT LEVEL", 0, 100, 60, "%",
                                lambda v: self.engine.set("output", v / 100))
        for w in (self.bass, self.drive, self.mix, self.output):
            layout.addWidget(w)

        echo = QGroupBox("ECHO CANCELLATION")
        el = QVBoxLayout(echo)
        self.aec_status = QLabel("AEC3: NOT STARTED")
        self.aec_status.setObjectName("aec")
        el.addWidget(self.aec_status)
        el.addWidget(QLabel(
            "WebRTC AEC3 + timestamp-aligned WASAPI loopback. "
            "Echo cancellation becomes ready after the reference path is learned."))
        layout.addWidget(echo)

        test = QGroupBox("BASS TEST — DELAYED MONITOR")
        tl = QVBoxLayout(test)
        self.test_delay = SliderRow("MONITOR DELAY", 100, 1000, 250, " ms")
        self.test_delay.slider.valueChanged.connect(
            lambda value: self.engine.monitor.configure(value))
        tl.addWidget(self.test_delay)
        row = QHBoxLayout()
        self.test_start = QPushButton("START BASS TEST")
        self.test_stop = QPushButton("STOP TEST")
        self.test_stop.setEnabled(False)
        self.test_start.clicked.connect(self.start_test)
        self.test_stop.clicked.connect(self.stop_test)
        row.addWidget(self.test_start)
        row.addWidget(self.test_stop)
        tl.addLayout(row)
        layout.addWidget(test)

        row = QHBoxLayout()
        self.start_button = QPushButton("START PROCESSING")
        self.stop_button = QPushButton("STOP")
        self.stop_button.setEnabled(False)
        self.start_button.clicked.connect(self.start_audio)
        self.stop_button.clicked.connect(self.stop_audio)
        row.addWidget(self.start_button)
        row.addWidget(self.stop_button)
        layout.addLayout(row)

        self.status = QLabel("● STOPPED")
        self.status.setObjectName("status")
        layout.addWidget(self.status)
        note = QLabel(
            "In your game/voice app select CABLE Output as microphone. "
            "Use headphones for BASS TEST. AEC3 only cancels audio present in the "
            "Windows default playback reference; it cannot fix a duplicate mic route "
            "or echo generated on another person's device.")
        note.setWordWrap(True)
        note.setObjectName("note")
        layout.addWidget(note)

        self.timer = QTimer(self)
        self.timer.setInterval(500)
        self.timer.timeout.connect(self.refresh_health)

        self.setStyleSheet("""
            QMainWindow, QWidget { background:#101216; color:#e7e9ed; font-family:Segoe UI; font-size:10pt; }
            QLabel#title { font-size:25pt; font-weight:800; letter-spacing:2px; color:#f3f4f6; }
            QLabel#subtitle { color:#9299a5; margin-bottom:12px; }
            QGroupBox { border:1px solid #343943; border-radius:8px; margin-top:10px; padding:10px; font-weight:700; color:#aeb6c3; }
            QComboBox { background:#1b2028; border:1px solid #3a414d; border-radius:5px; padding:8px; }
            QSlider::groove:horizontal { height:5px; background:#303641; border-radius:2px; }
            QSlider::handle:horizontal { background:#d5d9df; width:15px; margin:-5px 0; border-radius:7px; }
            QPushButton { background:#d9dde3; color:#111318; border:0; border-radius:6px; padding:10px; font-weight:800; }
            QPushButton:disabled { background:#343943; color:#777f8b; }
            QLabel#status { color:#e3a34b; font-weight:700; padding:5px 0; }
            QLabel#note { color:#aeb6c3; font-size:9pt; }
            QLabel#aec { color:#7bb6e8; font-weight:800; }
        """)

    def apply_preset(self, name):
        presets = {
            "BASS MONSTER": (18, 28, 100, 48),
            "CLIPPED RADIO": (10, 82, 100, 38),
            "DIRTY VOICE": (14, 62, 95, 42),
            "Clean": (0, 0, 100, 60),
        }
        if name in presets:
            for widget, value in zip(
                    (self.bass, self.drive, self.mix, self.output), presets[name]):
                widget.slider.setValue(value)

    def start_audio(self):
        if not self.virtual_box.count():
            QMessageBox.warning(self, "Virtual cable missing",
                                "Не найден виртуальный выход CABLE Input.")
            return
        try:
            self.engine.start(self.virtual_box.currentData())
            self.start_button.setEnabled(False)
            self.stop_button.setEnabled(True)
            self.status.setText("● LIVE — AEC3 / VIRTUAL MIC")
            self.timer.start()
        except Exception as exc:
            self.engine.stop()
            QMessageBox.critical(self, "Startup failed", str(exc))

    def refresh_health(self):
        try:
            data = self.engine.status()
            def find_aec_state(node):
                if isinstance(node, dict):
                    if "echo_path_ready" in node or "echo_path_quality_ready" in node:
                        return node
                    for value in node.values():
                        found = find_aec_state(value)
                        if found is not None:
                            return found
                elif isinstance(node, list):
                    for value in node:
                        found = find_aec_state(value)
                        if found is not None:
                            return found
                return None
            state = find_aec_state(data) or {}
            ready = state.get("echo_path_ready", False)
            quality = state.get("echo_path_quality_ready", False)
            suppression = state.get("echo_suppression_db", state.get("latest_echo_suppression_db"))
            if quality and suppression is not None:
                self.aec_status.setText(f"AEC3: READY · measured suppression {suppression:.1f} dB")
            elif ready:
                self.aec_status.setText("AEC3: ADAPTING · reference path active")
            else:
                alignment = data.get("alignment", {}) if isinstance(data, dict) else {}
                running = data.get("lifecycle", {}).get("running", True) if isinstance(data, dict) else True
                if not running:
                    self.aec_status.setText("AEC3: CAPTURE NOT RUNNING")
                elif isinstance(alignment, dict) and alignment.get("degraded"):
                    self.aec_status.setText("AEC3: ALIGNMENT DEGRADED — CHECK AUDIO DEVICES")
                else:
                    self.aec_status.setText("AEC3: WAITING FOR ACTIVE PLAYBACK REFERENCE")
        except Exception as exc:
            self.aec_status.setText("AEC3 ERROR — processing stopped")
            self.status.setText("● ERROR")
            self.timer.stop()
            QMessageBox.critical(self, "Audio capture failed", str(exc))
            self.stop_audio()

    def start_test(self):
        if not self.engine.running:
            QMessageBox.information(self, "Start processing first",
                                    "Сначала нажми START PROCESSING.")
            return
        try:
            if not self.monitor_box.count():
                raise RuntimeError("Не найден отдельный выход для BASS TEST.")
            self.engine.start_monitor(
                self.monitor_box.currentData(), self.test_delay.slider.value())
            self.test_start.setEnabled(False)
            self.test_stop.setEnabled(True)
        except Exception as exc:
            QMessageBox.critical(self, "BASS TEST", str(exc))

    def stop_test(self):
        self.engine.stop_monitor()
        self.test_start.setEnabled(True)
        self.test_stop.setEnabled(False)

    def stop_audio(self):
        self.timer.stop()
        try:
            self.engine.stop()
        except Exception as exc:
            QMessageBox.warning(self, "Audio shutdown", str(exc))
        finally:
            self.start_button.setEnabled(True)
            self.stop_button.setEnabled(False)
            self.test_start.setEnabled(True)
            self.test_stop.setEnabled(False)
            self.aec_status.setText("AEC3: NOT STARTED")
            self.status.setText("● STOPPED")

    def closeEvent(self, event):
        self.timer.stop()
        try:
            self.engine.stop()
        finally:
            event.accept()


if __name__ == "__main__":
    app = QApplication(sys.argv)
    window = MainWindow()
    window.show()
    sys.exit(app.exec())
