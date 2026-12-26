import sys
import threading
import time
from collections import deque

import numpy as np
import sounddevice as sd
import soundcard as sc
from PySide6.QtCore import Qt
from PySide6.QtWidgets import (
    QApplication, QMainWindow, QWidget, QVBoxLayout, QHBoxLayout,
    QLabel, QPushButton, QComboBox, QSlider, QGroupBox, QMessageBox
)

VIRTUAL_OUTPUT_HINTS = ("cable input", "vb-audio", "voicemeeter", "virtual")
RATE = 48000
BLOCK = 256


class ReferenceBuffer:
    """Thread-safe circular buffer for the WASAPI loopback reference."""
    def __init__(self, seconds=3, rate=RATE):
        self.data = np.zeros(int(seconds * rate), dtype=np.float32)
        self.write_pos = 0
        self.lock = threading.Lock()

    def write(self, samples):
        samples = np.asarray(samples, dtype=np.float32).reshape(-1)
        n = len(samples)
        with self.lock:
            if n >= len(self.data):
                self.data[:] = samples[-len(self.data):]
                self.write_pos += n
                return
            p = self.write_pos % len(self.data)
            first = min(n, len(self.data) - p)
            self.data[p:p + first] = samples[:first]
            if first < n:
                self.data[:n - first] = samples[first:]
            self.write_pos += n

    def read_delayed(self, n, delay_samples):
        with self.lock:
            end = self.write_pos - max(0, int(delay_samples))
            start = end - n
            if start < 0 or self.write_pos < n + delay_samples:
                return np.zeros(n, dtype=np.float32)
            idx = np.arange(start, end) % len(self.data)
            return self.data[idx].copy()


class NLMSAEC:
    """Lightweight adaptive echo canceller. Reference is Windows loopback audio."""
    def __init__(self, taps=96, mu=0.18):
        self.taps = taps
        self.mu = mu
        self.weights = np.zeros(taps, dtype=np.float32)
        self.history = np.zeros(taps, dtype=np.float32)

    def process(self, mic, reference):
        out = np.empty_like(mic, dtype=np.float32)
        eps = 1e-7
        for i in range(len(mic)):
            self.history[1:] = self.history[:-1]
            self.history[0] = reference[i]
            estimate = float(np.dot(self.weights, self.history))
            error = float(mic[i]) - estimate
            norm = float(np.dot(self.history, self.history)) + eps
            self.weights += (self.mu * error / norm) * self.history
            out[i] = error
        return out


class AudioEngine:
    def __init__(self):
        self.stream = None
        self.loopback_recorder = None
        self.loopback_thread = None
        self.loopback_stop = threading.Event()
        self.reference = ReferenceBuffer()
        self.aec = NLMSAEC()
        self.lock = threading.Lock()
        self.params = {"bass_db": 12.0, "drive": 0.18, "mix": 0.8, "output": 0.60,
                       "aec": True, "aec_delay_ms": 80}
        self.lp = None
        self.sample_rate = RATE
        self.monitor_stream = None
        self.monitor_buffer = np.zeros(RATE * 4, dtype=np.float32)
        self.monitor_write = 0
        self.monitor_read = 0
        self.monitor_lock = threading.Lock()
        self.monitor_delay_ms = 250
        self.monitor_active = False

    def set(self, key, value):
        with self.lock:
            self.params[key] = value

    def _loopback_worker(self, speaker_name):
        try:
            speakers = sc.all_speakers()
            speaker = next((s for s in speakers if s.name == speaker_name), None)
            if speaker is None:
                speaker = sc.default_speaker()
            with speaker.recorder(samplerate=RATE, channels=2, blocksize=480) as recorder:
                self.loopback_recorder = recorder
                while not self.loopback_stop.is_set():
                    block = recorder.record(numframes=480)
                    if block is None or len(block) == 0:
                        continue
                    mono = np.mean(np.asarray(block, dtype=np.float32), axis=1)
                    self.reference.write(mono)
        except Exception as exc:
            self.loopback_error = str(exc)

    def start_loopback(self, speaker_name):
        self.loopback_error = None
        self.loopback_stop.clear()
        self.loopback_thread = threading.Thread(
            target=self._loopback_worker, args=(speaker_name,), daemon=True)
        self.loopback_thread.start()

    def stop_loopback(self):
        self.loopback_stop.set()
        if self.loopback_thread and self.loopback_thread.is_alive():
            self.loopback_thread.join(timeout=1.0)
        self.loopback_thread = None
        self.loopback_recorder = None

    def _push_monitor(self, samples):
        samples = np.asarray(samples, dtype=np.float32).reshape(-1)
        with self.monitor_lock:
            for sample in samples:
                self.monitor_buffer[self.monitor_write % len(self.monitor_buffer)] = sample
                self.monitor_write += 1

    def _monitor_callback(self, outdata, frames, time_info, status):
        outdata.fill(0)
        with self.monitor_lock:
            delay = int(self.monitor_delay_ms * self.sample_rate / 1000)
            available_start = self.monitor_write - delay - frames
            if self.monitor_read == 0:
                self.monitor_read = max(0, available_start)
            if self.monitor_read < 0 or self.monitor_read + frames > self.monitor_write - delay:
                return
            idx = np.arange(self.monitor_read, self.monitor_read + frames) % len(self.monitor_buffer)
            mono = self.monitor_buffer[idx].copy()
            self.monitor_read += frames
        outdata[:, 0] = mono
        if outdata.shape[1] > 1:
            outdata[:, 1] = mono

    def start_monitor(self, output_id, delay_ms):
        self.stop_monitor()
        self.monitor_delay_ms = int(delay_ms)
        self.monitor_read = 0
        info = sd.query_devices(output_id)
        channels = max(1, min(2, int(info["max_output_channels"])))
        self.monitor_stream = sd.OutputStream(
            device=output_id, samplerate=self.sample_rate, channels=channels,
            dtype="float32", blocksize=BLOCK, callback=self._monitor_callback,
            latency="low")
        self.monitor_stream.start()
        self.monitor_active = True

    def stop_monitor(self):
        self.monitor_active = False
        if self.monitor_stream:
            try:
                self.monitor_stream.stop()
                self.monitor_stream.close()
            finally:
                self.monitor_stream = None
        with self.monitor_lock:
            self.monitor_read = self.monitor_write

    def callback(self, indata, outdata, frames, time_info, status):
        x = np.mean(indata, axis=1).astype(np.float32)
        with self.lock:
            p = dict(self.params)

        if p["aec"]:
            ref = self.reference.read_delayed(
                frames, int(p["aec_delay_ms"] * self.sample_rate / 1000))
            x = self.aec.process(x, ref)

        if self.lp is None:
            self.lp = 0.0
        cutoff = 130.0
        alpha = 1.0 - np.exp(-2.0 * np.pi * cutoff / self.sample_rate)
        low = np.empty_like(x)
        for i in range(frames):
            self.lp += alpha * (float(x[i]) - self.lp)
            low[i] = self.lp

        bass_linear = 10.0 ** (p["bass_db"] / 20.0) - 1.0
        eq = x + low * bass_linear
        drive = 1.0 + p["drive"] * 10.0
        saturated = np.tanh(eq * drive) / max(np.tanh(drive), 1e-6)
        processed = eq * (1.0 - p["mix"]) + saturated * p["mix"]

        peak = float(np.max(np.abs(processed))) if processed.size else 0.0
        if peak > 0.90:
            processed *= 0.90 / peak
        processed *= p["output"] * 0.90
        processed = np.clip(processed, -0.90, 0.90)
        self._push_monitor(processed)

        outdata[:] = 0
        for channel in range(outdata.shape[1]):
            outdata[:, channel] = processed

    def start(self, input_id, output_id, speaker_name):
        self.stop()
        input_info = sd.query_devices(input_id)
        output_info = sd.query_devices(output_id)
        self.sample_rate = int(input_info["default_samplerate"] or RATE)
        if self.sample_rate != RATE:
            self.sample_rate = RATE
        in_channels = max(1, min(2, int(input_info["max_input_channels"])))
        out_channels = max(1, min(2, int(output_info["max_output_channels"])))
        channels = min(in_channels, out_channels)
        self.lp = None
        self.aec = NLMSAEC()
        self.reference = ReferenceBuffer()
        self.start_loopback(speaker_name)
        self.stream = sd.Stream(
            device=(input_id, output_id), samplerate=self.sample_rate,
            blocksize=BLOCK, channels=(channels, channels), dtype="float32",
            callback=self.callback, latency="low")
        self.stream.start()

    def stop(self):
        self.stop_monitor()
        if self.stream:
            try:
                self.stream.stop()
                self.stream.close()
            finally:
                self.stream = None
        self.stop_loopback()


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
        self.slider.valueChanged.connect(
            lambda v: self.value_label.setText(f"{v}{suffix}"))
        if changed:
            self.slider.valueChanged.connect(changed)
        layout.addWidget(self.slider)


class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.engine = AudioEngine()
        self.setWindowTitle("MIC OVERDRIVE")
        self.setMinimumWidth(570)
        root = QWidget()
        self.setCentralWidget(root)
        layout = QVBoxLayout(root)
        title = QLabel("MIC OVERDRIVE")
        title.setObjectName("title")
        layout.addWidget(title)
        subtitle = QLabel("BASS / SATURATION / ECHO CONTROL")
        subtitle.setObjectName("subtitle")
        layout.addWidget(subtitle)

        devices = sd.query_devices()
        self.inputs = [(i, d["name"]) for i, d in enumerate(devices)
                       if d["max_input_channels"] > 0]
        self.outputs = [(i, d["name"]) for i, d in enumerate(devices)
                        if d["max_output_channels"] > 0]
        group = QGroupBox("AUDIO ROUTING")
        gl = QVBoxLayout(group)
        self.input_box = QComboBox()
        self.output_box = QComboBox()
        self.monitor_box = QComboBox()
        for i, name in self.inputs:
            self.input_box.addItem(name, i)
        for i, name in self.outputs:
            self.output_box.addItem(name, i)
            if not any(h in name.lower() for h in VIRTUAL_OUTPUT_HINTS):
                self.monitor_box.addItem(name, i)
        for index, name in self.outputs:
            if "cable input" in name.lower() or "vb-audio" in name.lower():
                self.output_box.setCurrentIndex(self.output_box.findData(index))
                break
        gl.addWidget(QLabel("Вход — физический микрофон"))
        gl.addWidget(self.input_box)
        gl.addWidget(QLabel("Выход обработки — виртуальный кабель (CABLE Input)"))
        gl.addWidget(self.output_box)
        gl.addWidget(QLabel("Наушники для BASS TEST"))
        gl.addWidget(self.monitor_box)
        layout.addWidget(group)

        preset_row = QHBoxLayout()
        preset_row.addWidget(QLabel("ПРЕСЕТ"))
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

        echo_group = QGroupBox("ECHO CONTROL")
        el = QVBoxLayout(echo_group)
        self.aec_toggle = QPushButton("AEC: ON")
        self.aec_toggle.setCheckable(True)
        self.aec_toggle.setChecked(True)
        self.aec_toggle.clicked.connect(self.toggle_aec)
        el.addWidget(self.aec_toggle)
        self.aec_delay = SliderRow("REFERENCE ALIGNMENT", 0, 300, 80, " ms",
                                   lambda v: self.engine.set("aec_delay_ms", v))
        el.addWidget(self.aec_delay)
        self.aec_note = QLabel(
            "AEC использует звук системного выхода как опорный сигнал. "
            "Лучше всего подавляет эхо от динамиков; не удаляет дублирование "
            "микрофона, созданное двумя независимыми маршрутами.")
        self.aec_note.setWordWrap(True)
        el.addWidget(self.aec_note)
        layout.addWidget(echo_group)

        test_group = QGroupBox("BASS TEST — DELAYED MONITOR")
        tl = QVBoxLayout(test_group)
        self.test_delay = SliderRow("ЗАДЕРЖКА ПРОСЛУШИВАНИЯ", 100, 1000, 250, " ms")
        tl.addWidget(self.test_delay)
        test_buttons = QHBoxLayout()
        self.test_button = QPushButton("START BASS TEST")
        self.test_stop = QPushButton("STOP TEST")
        self.test_stop.setEnabled(False)
        self.test_button.clicked.connect(self.start_test)
        self.test_stop.clicked.connect(self.stop_test)
        test_buttons.addWidget(self.test_button)
        test_buttons.addWidget(self.test_stop)
        tl.addLayout(test_buttons)
        layout.addWidget(test_group)

        buttons = QHBoxLayout()
        self.start_button = QPushButton("START PROCESSING")
        self.stop_button = QPushButton("STOP")
        self.stop_button.setEnabled(False)
        self.start_button.clicked.connect(self.start_audio)
        self.stop_button.clicked.connect(self.stop_audio)
        buttons.addWidget(self.start_button)
        buttons.addWidget(self.stop_button)
        layout.addLayout(buttons)
        self.status = QLabel("● STOPPED")
        self.status.setObjectName("status")
        layout.addWidget(self.status)
        note = QLabel(
            "В игре выбери CABLE Output как микрофон. BASS TEST выводит обработанный "
            "голос в выбранные наушники с задержкой — не используй колонки.")
        note.setWordWrap(True)
        note.setObjectName("note")
        layout.addWidget(note)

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
            QPushButton:checked { background:#65a8d8; }
            QLabel#status { color:#e3a34b; font-weight:700; padding:5px 0; }
            QLabel#note { color:#aeb6c3; font-size:9pt; }
        """)

    def toggle_aec(self, checked):
        self.engine.set("aec", checked)
        self.aec_toggle.setText("AEC: ON" if checked else "AEC: OFF")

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
        if not self.inputs or not self.outputs:
            QMessageBox.warning(self, "Audio devices", "Не найдены аудиоустройства.")
            return
        output_name = self.output_box.currentText().lower()
        if not any(hint in output_name for hint in VIRTUAL_OUTPUT_HINTS):
            QMessageBox.warning(
                self, "Нужен виртуальный кабель",
                "Выбери CABLE Input как выход обработки. Обычные наушники здесь выбирать нельзя.")
            return
        try:
            self.engine.start(
                self.input_box.currentData(), self.output_box.currentData(),
                self.monitor_box.currentText())
            self.start_button.setEnabled(False)
            self.stop_button.setEnabled(True)
            self.status.setText("● LIVE — VIRTUAL MIC / AEC")
            self.status.setStyleSheet("color:#65d18a; font-weight:700;")
        except Exception as e:
            self.engine.stop()
            QMessageBox.critical(self, "Не удалось запустить аудио", str(e))

    def start_test(self):
        if not self.engine.stream:
            QMessageBox.information(
                self, "Сначала запусти обработку",
                "Нажми START PROCESSING, затем включи BASS TEST.")
            return
        if not self.monitor_box.count():
            QMessageBox.warning(self, "Нет выхода", "Не найдено устройство для наушников.")
            return
        try:
            self.engine.start_monitor(
                self.monitor_box.currentData(), self.test_delay.slider.value())
            self.test_button.setEnabled(False)
            self.test_stop.setEnabled(True)
        except Exception as e:
            QMessageBox.critical(self, "BASS TEST", str(e))

    def stop_test(self):
        self.engine.stop_monitor()
        self.test_button.setEnabled(True)
        self.test_stop.setEnabled(False)

    def stop_audio(self):
        self.engine.stop()
        self.start_button.setEnabled(True)
        self.stop_button.setEnabled(False)
        self.test_button.setEnabled(True)
        self.test_stop.setEnabled(False)
        self.status.setText("● STOPPED")
        self.status.setStyleSheet("color:#e3a34b; font-weight:700;")

    def closeEvent(self, event):
        self.engine.stop()
        event.accept()


if __name__ == "__main__":
    app = QApplication(sys.argv)
    window = MainWindow()
    window.show()
    sys.exit(app.exec())
