import sys
import threading
import queue

import numpy as np
import sounddevice as sd
from pedalboard import PitchShift
from PySide6.QtCore import Qt
from PySide6.QtWidgets import (
    QApplication, QMainWindow, QWidget, QVBoxLayout, QHBoxLayout,
    QLabel, QPushButton, QComboBox, QSlider, QGroupBox, QMessageBox,
    QTabWidget, QScrollArea, QSizePolicy
)

APP_VERSION = "0.3.0"
RATE = 48000
BLOCK = 480
VIRTUAL_HINTS = ("cable input", "vb-audio", "voicemeeter", "virtual")


class AudioRing:
    """Bounded mono float ring buffer."""
    def __init__(self, seconds=0.25):
        self.data = np.zeros(int(RATE * seconds), dtype=np.float32)
        self.write_pos = 0
        self.read_pos = 0
        self.lock = threading.Lock()
        self.underruns = 0
        self.overruns = 0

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
                return
            overflow = self.write_pos + len(samples) - self.read_pos - cap
            if overflow > 0:
                self.read_pos += overflow
                self.overruns += 1
            pos = self.write_pos % cap
            first = min(len(samples), cap - pos)
            self.data[pos:pos + first] = samples[:first]
            if first < len(samples):
                self.data[:len(samples) - first] = samples[first:]
            self.write_pos += len(samples)

    def pop(self, count):
        out = np.zeros(count, dtype=np.float32)
        with self.lock:
            available = min(count, max(0, self.write_pos - self.read_pos))
            if available:
                pos = self.read_pos % len(self.data)
                first = min(available, len(self.data) - pos)
                out[:first] = self.data[pos:pos + first]
                if first < available:
                    out[first:available] = self.data[:available - first]
                self.read_pos += available
            if available < count:
                self.underruns += 1
        return out


class AudioEngine:
    """Physical mic -> DSP -> one virtual-mic output. No loopback or mic monitor."""
    def __init__(self):
        self.input_stream = None
        self.output_stream = None
        self.output_fifo = AudioRing()
        self.frame_queue = queue.Queue(maxsize=8)
        self.worker_stop = threading.Event()
        self.worker = None
        self.lock = threading.Lock()
        self.params = {
            "bass_db": 0.0, "low_mid_db": 0.0, "presence_db": 0.0,
            "treble_db": 0.0, "gate": 0.0, "compress": 0.0,
            "drive": 0.0, "output": 0.75,
            "voice_preset": "OFF", "pitch": 0.0, "voice_intensity": 75.0
        }
        self.pitch_plugin = PitchShift(semitones=0.0)
        self.pitch_active = False
        self.robot_phase = 0.0
        self.radio_low = 0.0
        self.radio_high = 0.0
        self.running = False
        self.last_error = None
        self.lp130 = 0.0
        self.lp300 = 0.0
        self.lp3k = 0.0
        self.noise_floor = 0.002
        self.dropped_frames = 0
        self.input_status_count = 0
        self.output_status_count = 0
        self.output_channels = 2

    def set(self, key, value):
        with self.lock:
            self.params[key] = value if key == "voice_preset" else float(value)

    def _mic_callback(self, indata, frames, time_info, status):
        if status:
            self.input_status_count += 1
        mono = np.asarray(indata[:, 0], dtype=np.float32).copy()
        try:
            self.frame_queue.put_nowait(mono)
        except queue.Full:
            # Drop the oldest frame, not the newest: avoid growing speech delay.
            try:
                self.frame_queue.get_nowait()
                self.frame_queue.task_done()
            except queue.Empty:
                pass
            self.dropped_frames += 1
            try:
                self.frame_queue.put_nowait(mono)
            except queue.Full:
                self.dropped_frames += 1

    def _output_callback(self, outdata, frames, time_info, status):
        if status:
            self.output_status_count += 1
        mono = self.output_fifo.pop(frames)
        outdata.fill(0)
        for channel in range(outdata.shape[1]):
            outdata[:, channel] = mono

    @staticmethod
    def _one_pole(x, cutoff, previous):
        alpha = 1.0 - np.exp(-2.0 * np.pi * cutoff / RATE)
        y = np.empty_like(x)
        state = previous
        for i, sample in enumerate(x):
            state += alpha * (float(sample) - state)
            y[i] = state
        return y, state

    def _process_frame(self, x):
        if not x.size:
            return
        with self.lock:
            p = dict(self.params)

        low130, self.lp130 = self._one_pole(x, 130.0, self.lp130)
        low300, self.lp300 = self._one_pole(x, 300.0, self.lp300)
        low3k, self.lp3k = self._one_pole(x, 3000.0, self.lp3k)
        low_mid = low300 - low130
        presence = low3k - low300
        high = x - low3k
        y = (low130 * (10.0 ** (p["bass_db"] / 20.0)) +
             low_mid * (10.0 ** (p["low_mid_db"] / 20.0)) +
             presence * (10.0 ** (p["presence_db"] / 20.0)) +
             high * (10.0 ** (p["treble_db"] / 20.0)))

        # Adaptive gate with a slow noise-floor estimate.
        rms = float(np.sqrt(np.mean(x * x) + 1e-12))
        if rms < max(0.0005, self.noise_floor * 2.5):
            self.noise_floor = 0.995 * self.noise_floor + 0.005 * rms
        gate_threshold = p["gate"] / 100.0 * 0.04
        if gate_threshold > 0:
            level = float(np.sqrt(np.mean(y * y) + 1e-12))
            gate_gain = min(1.0, max(0.0, (level - gate_threshold * 0.45) /
                                     max(gate_threshold * 0.55, 1e-5)))
            y = y * gate_gain

        # Voice changer: pitch shifting and lightweight character effects.
        preset = p.get("voice_preset", "OFF")
        intensity = max(0.0, min(100.0, p.get("voice_intensity", 75.0))) / 100.0
        preset_pitch = {"DEEP": -5.0, "HIGH": 5.0, "MONSTER": -8.0}.get(preset, 0.0)
        if preset == "CUSTOM":
            preset_pitch = p.get("pitch", 0.0)
        shift = preset_pitch * intensity
        if abs(shift) >= 0.05:
            try:
                self.pitch_plugin.semitones = float(shift)
                first = not self.pitch_active
                if first:
                    self.pitch_plugin.reset()
                self.pitch_active = True
                shifted = self.pitch_plugin.process(
                    np.asarray(y, dtype=np.float32), RATE,
                    buffer_size=BLOCK, reset=first
                )
                if shifted.size:
                    y = shifted.reshape(-1)
                else:
                    return
            except Exception as exc:
                self.last_error = f"Voice changer: {exc}"
                self.pitch_active = False
        elif self.pitch_active:
            self.pitch_plugin.reset()
            self.pitch_active = False

        if preset == "ROBOT":
            n = len(y)
            phase = self.robot_phase + (2.0 * np.pi * 42.0 / RATE) * np.arange(n)
            carrier = np.sin(phase).astype(np.float32)
            mix = 0.25 + 0.65 * intensity
            y = y * ((1.0 - mix) + mix * carrier)
            self.robot_phase = float((phase[-1] + 2.0 * np.pi * 42.0 / RATE) % (2.0 * np.pi))
        elif preset == "RADIO":
            low, self.radio_low = self._one_pole(y, 320.0, self.radio_low)
            high, self.radio_high = self._one_pole(y, 3200.0, self.radio_high)
            band = high - low
            y = y * (1.0 - intensity) + band * intensity
        elif preset == "MONSTER":
            drive = 1.0 + 8.0 * intensity
            y = np.tanh(y * drive) / max(np.tanh(drive), 1e-6)

        # Soft-knee style compressor and peak limiter.
        amount = p["compress"] / 100.0
        if amount > 0:
            threshold = 0.35 - 0.22 * amount
            peak = float(np.max(np.abs(y)))
            if peak > threshold:
                target = threshold + (peak - threshold) * (1.0 - 0.75 * amount)
                y = y * (target / max(peak, 1e-8))
        y = np.clip(y * p["output"], -0.95, 0.95)
        self.output_fifo.push(y.astype(np.float32))

    def _worker_loop(self):
        while not self.worker_stop.is_set() or not self.frame_queue.empty():
            try:
                frame = self.frame_queue.get(timeout=0.1)
            except queue.Empty:
                continue
            try:
                self._process_frame(frame)
            except Exception as exc:
                self.last_error = f"DSP error: {exc}"
                self.worker_stop.set()
            finally:
                self.frame_queue.task_done()

    def start(self, input_id, output_id):
        self.stop()
        self.last_error = None
        self.output_fifo = AudioRing(seconds=0.25)
        self.frame_queue = queue.Queue(maxsize=8)
        self.worker_stop.clear()
        self.lp130 = self.lp300 = self.lp3k = 0.0
        self.radio_low = self.radio_high = 0.0
        self.robot_phase = 0.0
        self.pitch_plugin.reset()
        self.pitch_active = False
        self.dropped_frames = 0
        self.worker = threading.Thread(target=self._worker_loop,
                                       name="MicDSP", daemon=True)
        self.worker.start()
        try:
            # Validate both endpoints before opening either stream.
            in_info = sd.query_devices(input_id)
            out_info = sd.query_devices(output_id)
            if int(in_info.get("max_input_channels", 0)) < 1:
                raise RuntimeError("Выбранное устройство не является микрофонным входом.")
            max_out = int(out_info.get("max_output_channels", 0))
            if max_out < 1:
                raise RuntimeError("Выбранное устройство не поддерживает вывод.")
            self.output_channels = 2 if max_out >= 2 else 1
            try:
                sd.check_input_settings(device=input_id, channels=1, samplerate=RATE, dtype="float32")
                sd.check_output_settings(device=output_id, channels=self.output_channels, samplerate=RATE, dtype="float32")
            except Exception as exc:
                raise RuntimeError("Устройство не поддерживает 48 kHz / float32. Выставь 48 kHz в Windows или выбери другое устройство. " + str(exc)) from exc
            # Output-only route: never capture system/game playback or monitor to speakers.
            self.output_stream = sd.OutputStream(
                device=output_id, samplerate=RATE, channels=self.output_channels,
                dtype="float32", blocksize=BLOCK,
                callback=self._output_callback, latency="high"
            )
            self.output_stream.start()
            self.input_stream = sd.InputStream(
                device=input_id, samplerate=RATE, channels=1,
                dtype="float32", blocksize=BLOCK,
                callback=self._mic_callback, latency="high"
            )
            self.input_stream.start()
            self.running = True
        except Exception:
            self.stop()
            raise

    def stop(self):
        errors = []
        self.worker_stop.set()
        for attr in ("input_stream", "output_stream"):
            stream = getattr(self, attr)
            if stream:
                setattr(self, attr, None)
                try:
                    stream.stop()
                except Exception as exc:
                    errors.append(str(exc))
                try:
                    stream.close()
                except Exception as exc:
                    errors.append(str(exc))
        if self.worker and self.worker.is_alive():
            self.worker.join(timeout=1.5)
        if self.worker and self.worker.is_alive():
            errors.append("DSP worker did not stop in time")
        self.worker = None
        self.running = False
        self.output_fifo = AudioRing(seconds=0.25)
        try:
            while True:
                self.frame_queue.get_nowait()
                self.frame_queue.task_done()
        except queue.Empty:
            pass
        if errors:
            raise RuntimeError("; ".join(errors))


class SliderRow(QWidget):
    def __init__(self, title, minimum, maximum, value, suffix="", changed=None):
        super().__init__()
        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 3, 0, 3)
        top = QHBoxLayout()
        top.addWidget(QLabel(title))
        self.value_label = QLabel(f"{value}{suffix}")
        self.value_label.setAlignment(Qt.AlignRight)
        top.addWidget(self.value_label)
        layout.addLayout(top)
        self.slider = QSlider(Qt.Horizontal)
        self.slider.setRange(minimum, maximum)
        self.slider.setValue(value)
        self.slider.valueChanged.connect(
            lambda v: self.value_label.setText(f"{v}{suffix}"))
        if changed:
            self.slider.valueChanged.connect(changed)
        layout.addWidget(self.slider)


class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.engine = AudioEngine()
        self.setWindowTitle("MIC OVERDRIVE — GAMING MIC")
        self.setMinimumSize(720, 600)
        self.resize(1040, 820)

        # The whole interface lives in a resizable scroll area. On short
        # screens/DPI scaling, content scrolls instead of being clipped.
        page_scroll = QScrollArea()
        page_scroll.setWidgetResizable(True)
        page_scroll.setFrameShape(QScrollArea.NoFrame)
        page_scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        root = QWidget()
        root.setMinimumWidth(0)
        page_scroll.setWidget(root)
        self.setCentralWidget(page_scroll)

        layout = QVBoxLayout(root)
        layout.setContentsMargins(22, 18, 22, 18)
        layout.setSpacing(12)

        title = QLabel("MIC OVERDRIVE")
        title.setObjectName("title")
        layout.addWidget(title)
        subtitle = QLabel("GAMING MICROPHONE PROCESSOR · WINDOWS / STEAM")
        subtitle.setObjectName("subtitle")
        layout.addWidget(subtitle)

        try:
            devices = sd.query_devices()
        except Exception as exc:
            devices = []
            QMessageBox.warning(self, "Audio devices", str(exc))
        self.input_devices = [
            (i, d["name"]) for i, d in enumerate(devices)
            if d["max_input_channels"] >= 1
            and not any(tag in d["name"].lower() for tag in
                        ("loopback", "stereo mix", "what u hear", "cable output", "voicemeeter", "virtual"))
        ]
        self.output_devices = [(i, d["name"]) for i, d in enumerate(devices)
                               if d["max_output_channels"] >= 1]

        tabs = QTabWidget()
        tabs.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Minimum)
        processor_page = QWidget()
        processor_page.setMinimumWidth(0)
        processor_layout = QVBoxLayout(processor_page)
        processor_layout.setContentsMargins(8, 12, 8, 12)
        processor_layout.setSpacing(12)

        route = QGroupBox("MICROPHONE ROUTING")
        rl = QVBoxLayout(route)
        rl.addWidget(QLabel("PHYSICAL MICROPHONE"))
        self.input_box = QComboBox()
        for i, name in self.input_devices:
            self.input_box.addItem(name, i)
        self.input_box.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
        self.input_box.setMinimumContentsLength(24)
        self.input_box.setToolTip("Полное имя выбранного физического микрофона")
        rl.addWidget(self.input_box)
        rl.addWidget(QLabel("VIRTUAL MICROPHONE OUTPUT"))
        self.output_box = QComboBox()
        for i, name in self.output_devices:
            self.output_box.addItem(name, i)
        for i, name in self.output_devices:
            if "cable input" in name.lower():
                self.output_box.setCurrentIndex(self.output_box.findData(i))
                break
        self.output_box.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
        self.output_box.setMinimumContentsLength(24)
        self.output_box.setToolTip("Полное имя выбранного виртуального выхода")
        rl.addWidget(self.output_box)
        route_hint = QLabel(
            "In Steam and each game, select the matching virtual recording device "
            "(usually CABLE Output). Your normal headphone output stays unchanged.")
        route_hint.setWordWrap(True)
        rl.addWidget(route_hint)
        processor_layout.addWidget(route)

        eq = QGroupBox("VOICE EQ")
        el = QVBoxLayout(eq)
        self.sliders = {}
        specs = [
            ("BASS", "bass_db", -12, 18, 0, " dB"),
            ("LOW MID", "low_mid_db", -12, 12, 0, " dB"),
            ("PRESENCE", "presence_db", -12, 12, 0, " dB"),
            ("TREBLE", "treble_db", -12, 12, 0, " dB"),
        ]
        for title, key, lo, hi, val, suffix in specs:
            w = SliderRow(title, lo, hi, val, suffix,
                          lambda v, k=key: self.engine.set(k, v))
            self.sliders[key] = w
            el.addWidget(w)
        processor_layout.addWidget(eq)

        fx = QGroupBox("VOICE PROCESSING")
        fl = QVBoxLayout(fx)
        for title, key, val in [
            ("NOISE GATE", "gate", 15),
            ("COMPRESSION", "compress", 25),
            ("OUTPUT LEVEL", "output", 75),
        ]:
            w = SliderRow(title, 0, 100, val, "%",
                          lambda v, k=key: self.engine.set(
                              k, v / 100 if k == "output" else v))
            self.sliders[key] = w
            fl.addWidget(w)
        processor_layout.addWidget(fx)
        processor_layout.addStretch(1)

        voice_page = QWidget()
        voice_page.setMinimumWidth(0)
        voice_layout = QVBoxLayout(voice_page)
        voice_layout.setContentsMargins(8, 12, 8, 12)
        voice_layout.setSpacing(12)
        voice_group = QGroupBox("VOICE CHANGER")
        voice_group_layout = QVBoxLayout(voice_group)
        voice_group_layout.addWidget(QLabel("VOICE PRESET"))
        self.voice_preset = QComboBox()
        for label, key in [
            ("Original", "OFF"), ("Deep", "DEEP"), ("High", "HIGH"),
            ("Robot", "ROBOT"), ("Radio", "RADIO"), ("Monster", "MONSTER"),
            ("Custom", "CUSTOM")
        ]:
            self.voice_preset.addItem(label, key)
        self.voice_preset.currentIndexChanged.connect(
            lambda _i: self.engine.set("voice_preset", self.voice_preset.currentData()))
        voice_group_layout.addWidget(self.voice_preset)

        self.voice_pitch = SliderRow(
            "CUSTOM PITCH", -12, 12, 0, " semitones",
            lambda v: self._set_custom_pitch(v))
        voice_group_layout.addWidget(self.voice_pitch)
        self.voice_intensity = SliderRow(
            "EFFECT INTENSITY", 0, 100, 75, "%",
            lambda v: self.engine.set("voice_intensity", v))
        voice_group_layout.addWidget(self.voice_intensity)
        voice_hint = QLabel(
            "Deep / High / Monster shift pitch. Robot adds synthetic modulation. "
            "Radio narrows the voice band. Custom lets you set pitch manually.")
        voice_hint.setWordWrap(True)
        voice_group_layout.addWidget(voice_hint)
        voice_layout.addWidget(voice_group)
        voice_layout.addStretch(1)

        tabs.addTab(processor_page, "MIC PROCESSOR")
        tabs.addTab(voice_page, "VOICE CHANGER")
        layout.addWidget(tabs)

        row = QHBoxLayout()
        row.setSpacing(10)
        self.start_button = QPushButton("START PROCESSING")
        self.stop_button = QPushButton("STOP")
        self.stop_button.setEnabled(False)
        self.start_button.clicked.connect(self.start_audio)
        self.stop_button.clicked.connect(self.stop_audio)
        row.addWidget(self.start_button)
        row.addWidget(self.stop_button)
        self.start_button.setMinimumHeight(42)
        self.stop_button.setMinimumHeight(42)
        layout.addLayout(row)

        self.status = QLabel("● STOPPED")
        self.status.setObjectName("status")
        layout.addWidget(self.status)
        note = QLabel(
            "One-way processing: only your physical microphone is captured and "
            "processed. Game audio and incoming voices are never routed through "
            "this app. No sidetone / self-monitoring is created. Select CABLE Output "
            "as the microphone in Steam voice settings and in games that use their "
            "own input selection. Disable any parallel selection of the physical mic. "
            "In Windows Sound > Recording > Microphone Properties > Listen, keep "
            "'Listen to this device' OFF. Never select Stereo Mix / loopback as input.")
        note.setWordWrap(True)
        note.setMinimumWidth(0)
        note.setObjectName("note")
        layout.addWidget(note)

        self.setStyleSheet("""
            QMainWindow, QWidget { background:#101216; color:#e7e9ed; font-family:Segoe UI; font-size:10pt; }
            QLabel#title { font-size:25pt; font-weight:800; letter-spacing:2px; color:#f3f4f6; }
            QLabel#subtitle { color:#9299a5; margin-bottom:10px; }
            QGroupBox { border:1px solid #343943; border-radius:8px; margin-top:10px; padding:10px; font-weight:700; color:#aeb6c3; }
            QComboBox { background:#1b2028; border:1px solid #3a414d; border-radius:5px; padding:8px; min-height:20px; }
            QComboBox QAbstractItemView { background:#1b2028; selection-background-color:#394454; }
            QGroupBox { min-width:0; }
            QTabWidget::pane { border:1px solid #343943; border-radius:7px; top:-1px; }
            QTabBar::tab { padding:9px 14px; }
            QSlider::groove:horizontal { height:5px; background:#303641; border-radius:2px; }
            QSlider::handle:horizontal { background:#d5d9df; width:15px; margin:-5px 0; border-radius:7px; }
            QPushButton { background:#d9dde3; color:#111318; border:0; border-radius:6px; padding:10px; font-weight:800; }
            QPushButton:disabled { background:#343943; color:#777f8b; }
            QLabel#status { color:#e3a34b; font-weight:700; padding:5px 0; }
            QLabel#note { color:#aeb6c3; font-size:9pt; }
        """)

    def _set_custom_pitch(self, value):
        self.engine.set("pitch", value)
        self.voice_preset.blockSignals(True)
        self.voice_preset.setCurrentIndex(self.voice_preset.findData("CUSTOM"))
        self.voice_preset.blockSignals(False)
        self.engine.set("voice_preset", "CUSTOM")

    def start_audio(self):
        if not self.input_box.count():
            QMessageBox.warning(self, "Microphone missing",
                                "Не найдено устройство записи.")
            return
        if not self.output_box.count():
            QMessageBox.warning(self, "Virtual mic missing",
                                "Не найден виртуальный выход. Установи VB-CABLE.")
            return
        output_name = self.output_box.currentText().lower()
        if not any(tag in output_name for tag in ("cable input", "vb-audio", "voicemeeter", "virtual")):
            answer = QMessageBox.warning(
                self, "Check output device",
                "Выбран неочевидный виртуальный выход. Для Steam нужен VB-CABLE Input "
                "(в игре он отображается как CABLE Output). Продолжить?",
                QMessageBox.Yes | QMessageBox.No, QMessageBox.No)
            if answer != QMessageBox.Yes:
                return
        try:
            self.engine.start(self.input_box.currentData(),
                              self.output_box.currentData())
            self.start_button.setEnabled(False)
            self.stop_button.setEnabled(True)
            self.status.setText("● LIVE — PROCESSED VIRTUAL MICROPHONE")
        except Exception as exc:
            QMessageBox.critical(self, "Startup failed", str(exc))
            self.status.setText("● ERROR")

    def stop_audio(self):
        try:
            self.engine.stop()
        except Exception as exc:
            QMessageBox.warning(self, "Audio shutdown", str(exc))
        self.start_button.setEnabled(True)
        self.stop_button.setEnabled(False)
        self.status.setText("● STOPPED")

    def closeEvent(self, event):
        try:
            self.engine.stop()
        finally:
            event.accept()


if __name__ == "__main__":
    app = QApplication(sys.argv)
    window = MainWindow()
    window.show()
    sys.exit(app.exec())
