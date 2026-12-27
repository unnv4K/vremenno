using System.Diagnostics;
using System.Drawing;
using System.IO;
using Microsoft.Win32;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

namespace TgWindowClicker;

internal static class Program
{
    private const string WatchdogMutexName = @"Local\TelegramWindowClicker.Watchdog";
    private const string WorkerMutexName = @"Local\TelegramWindowClicker.Worker";
    private static readonly string LogDirectory = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "TelegramWindowClicker");
    private static readonly string LogPath = Path.Combine(LogDirectory, "clicker.log");

    [STAThread]
    static void Main(string[] args)
    {
        bool workerMode = args.Any(x => x.Equals("--worker", StringComparison.OrdinalIgnoreCase));
        using var mutex = new Mutex(true, workerMode ? WorkerMutexName : WatchdogMutexName, out bool createdNew);
        if (!createdNew)
            return;

        if (workerMode)
            RunWorker(args);
        else
            RunWatchdog(args);
    }

    private static void RunWorker(string[] args)
    {
        try
        {
            MainForm.StartInTray = args.Any(x => x.Equals("--tray", StringComparison.OrdinalIgnoreCase));
            Application.SetUnhandledExceptionMode(UnhandledExceptionMode.ThrowException);
            ApplicationConfiguration.Initialize();
            Application.Run(new MainForm());
        }
        catch (Exception ex)
        {
            WriteLog($"Рабочий процесс аварийно завершился: {ex}");
            Environment.ExitCode = 1;
        }
    }

    private static void RunWatchdog(string[] args)
    {
        string? exePath = Environment.ProcessPath;
        if (string.IsNullOrWhiteSpace(exePath))
        {
            WriteLog("Сторож не смог определить путь к EXE.");
            return;
        }

        bool startInTray = args.Any(x => x.Equals("--tray", StringComparison.OrdinalIgnoreCase));
        int crashCount = 0;

        while (true)
        {
            var startedAt = DateTime.UtcNow;
            try
            {
                var startInfo = new ProcessStartInfo
                {
                    FileName = exePath,
                    UseShellExecute = false,
                    WorkingDirectory = AppContext.BaseDirectory
                };
                startInfo.ArgumentList.Add("--worker");
                if (startInTray)
                    startInfo.ArgumentList.Add("--tray");

                using var worker = Process.Start(startInfo);
                if (worker == null)
                {
                    WriteLog("Сторож не смог запустить рабочий процесс.");
                    return;
                }

                WriteLog($"Рабочий процесс запущен. PID={worker.Id}.");
                worker.WaitForExit();

                if (worker.ExitCode == 0)
                {
                    WriteLog("Рабочий процесс завершён штатно.");
                    return;
                }

                var uptime = DateTime.UtcNow - startedAt;
                crashCount = uptime > TimeSpan.FromMinutes(10) ? 1 : crashCount + 1;
                if (crashCount > 5)
                {
                    WriteLog("Рабочий процесс завершался с ошибкой более пяти раз подряд. Автоперезапуск остановлен.");
                    return;
                }

                int delaySeconds = Math.Min(30, 2 * crashCount);
                WriteLog($"Рабочий процесс завершился с кодом {worker.ExitCode}. Перезапуск через {delaySeconds} с.");
                Thread.Sleep(TimeSpan.FromSeconds(delaySeconds));
            }
            catch (Exception ex)
            {
                WriteLog($"Ошибка сторожа: {ex}");
                Thread.Sleep(TimeSpan.FromSeconds(10));
            }
        }
    }

    internal static void WriteLog(string message)
    {
        try
        {
            Directory.CreateDirectory(LogDirectory);
            File.AppendAllText(LogPath, $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff}] {message}{Environment.NewLine}");
        }
        catch
        {
            // Logging must never crash the watchdog or the clicker.
        }
    }
}

internal sealed class WindowItem
{
    public IntPtr Handle { get; init; }
    public string Title { get; init; } = "";
    public string ProcessName { get; init; } = "";
    public uint ProcessId { get; init; }
    public override string ToString() => $"{Title}  [{ProcessName}]";
}

internal sealed class MainForm : Form
{
    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumWindowsProc callback, IntPtr extra);
    private delegate bool EnumWindowsProc(IntPtr hwnd, IntPtr lParam);
    [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetWindowText(IntPtr hwnd, StringBuilder text, int max);
    [DllImport("user32.dll")] private static extern bool GetClientRect(IntPtr hwnd, out RECT rect);
    [DllImport("user32.dll")] private static extern bool PrintWindow(IntPtr hwnd, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] private static extern bool PostMessage(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] private static extern bool ClientToScreen(IntPtr hwnd, ref POINT point);
    [DllImport("user32.dll")] private static extern bool ScreenToClient(IntPtr hwnd, ref POINT point);
    [DllImport("user32.dll")] private static extern IntPtr WindowFromPoint(POINT point);
    [DllImport("user32.dll")] private static extern bool IsChild(IntPtr parent, IntPtr child);
    [DllImport("user32.dll")] private static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);
    [DllImport("user32.dll")] private static extern bool EnumChildWindows(IntPtr parent, EnumWindowsProc callback, IntPtr extra);
    [DllImport("user32.dll")] private static extern bool IsWindow(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint processId);

    [StructLayout(LayoutKind.Sequential)] private struct RECT { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] private struct POINT { public int X, Y; public POINT(int x, int y) { X = x; Y = y; } }
    private const uint PW_RENDERFULLCONTENT = 2;
    private const uint WM_MOUSEMOVE = 0x0200, WM_LBUTTONDOWN = 0x0201, WM_LBUTTONUP = 0x0202;
    private const int MK_LBUTTON = 0x0001;
    private static readonly uint OwnProcessId = (uint)Environment.ProcessId;
    private static readonly string LogDirectory = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "TelegramWindowClicker");
    private static readonly string LogPath = Path.Combine(LogDirectory, "clicker.log");

    private readonly ComboBox windows = new() { DropDownStyle = ComboBoxStyle.DropDownList, Width = 390 };
    private readonly PictureBox preview = new() { Dock = DockStyle.Fill, BackColor = Color.FromArgb(22, 24, 28), SizeMode = PictureBoxSizeMode.Zoom, Cursor = Cursors.Cross };
    private readonly NumericUpDown interval = new() { Minimum = 1, Maximum = 3600, Value = 7, Width = 80 };
    private readonly Label pointLabel = new() { AutoSize = true, Text = "Точка: не выбрана" };
    private readonly Label status = new() { AutoSize = true, Text = "Выбери окно Telegram Desktop и точку на предпросмотре." };
    private readonly Button refreshButton = new() { Text = "Обновить окна", AutoSize = true };
    private readonly Button startButton = new() { Text = "Старт", AutoSize = true, Enabled = false };
    private readonly Button stopButton = new() { Text = "Стоп", AutoSize = true, Enabled = false };
    private readonly CheckBox startWithWindows = new() { Text = "Запускать с Windows", AutoSize = true, Margin = new Padding(12, 5, 0, 0) };
    private readonly System.Windows.Forms.Timer captureTimer = new() { Interval = 500 };
    private readonly NotifyIcon trayIcon;
    private bool allowExit;
    public static bool StartInTray { get; set; }
    private CancellationTokenSource? clickLoopCts;
    private IntPtr selectedHwnd;
    private uint selectedProcessId;
    private string selectedProcessName = "";
    private string selectedWindowTitle = "";
    private Bitmap? currentFrame;
    private Point? clickPoint;
    private volatile bool running;
    private int activeIntervalSeconds = 7;
    private int consecutiveFailures;
    private DateTime lastClickAt = DateTime.MinValue;

    public MainForm()
    {
        Text = "Telegram Window Clicker";
        Width = 1050; Height = 720; MinimumSize = new Size(760, 520);
        BackColor = Color.FromArgb(29, 31, 36); ForeColor = Color.Gainsboro;
        Font = new Font("Segoe UI", 9F);

        var top = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 48, Padding = new Padding(10, 8, 8, 4), BackColor = Color.FromArgb(37, 40, 46), WrapContents = false };
        top.Controls.Add(new Label { Text = "Окно:", AutoSize = true, Margin = new Padding(0, 7, 5, 0) });
        top.Controls.Add(windows); top.Controls.Add(refreshButton);
        top.Controls.Add(new Label { Text = "Интервал, сек:", AutoSize = true, Margin = new Padding(14, 7, 5, 0) });
        top.Controls.Add(interval); top.Controls.Add(startButton); top.Controls.Add(stopButton);
        top.Controls.Add(startWithWindows);

        var trayMenu = new ContextMenuStrip();
        trayMenu.Items.Add("Открыть", null, (_, _) => RestoreFromTray());
        trayMenu.Items.Add("Открыть журнал", null, (_, _) => OpenLogFolder());
        trayMenu.Items.Add("Выход", null, (_, _) => ExitApplication());
        trayIcon = new NotifyIcon
        {
            Text = "Telegram Window Clicker",
            Icon = SystemIcons.Application,
            ContextMenuStrip = trayMenu,
            Visible = true
        };
        trayIcon.DoubleClick += (_, _) => RestoreFromTray();

        var bottom = new FlowLayoutPanel { Dock = DockStyle.Bottom, Height = 42, Padding = new Padding(10, 8, 8, 4), BackColor = Color.FromArgb(37, 40, 46), WrapContents = false };
        bottom.Controls.Add(pointLabel); bottom.Controls.Add(new Label { Text = "   •   ", AutoSize = true }); bottom.Controls.Add(status);
        Controls.Add(preview); Controls.Add(bottom); Controls.Add(top);

        refreshButton.Click += (_, _) => RefreshWindows();
        windows.SelectedIndexChanged += (_, _) => SelectWindow();
        preview.MouseClick += PreviewClicked;
        startButton.Click += (_, _) => StartClicking();
        stopButton.Click += (_, _) => StopClicking("Остановлено.");
        startWithWindows.Checked = IsStartupEnabled();
        startWithWindows.CheckedChanged += (_, _) => SetStartupEnabled(startWithWindows.Checked);
        captureTimer.Tick += (_, _) => CaptureSelectedWindow();
        Resize += (_, _) => { if (WindowState == FormWindowState.Minimized) HideToTray(); };
        Shown += (_, _) => { if (StartInTray) HideToTray(); };
        FormClosing += HandleFormClosing;
        FormClosed += (_, _) => { trayIcon.Visible = false; trayIcon.Dispose(); captureTimer.Dispose(); currentFrame?.Dispose(); };
        RefreshWindows(); captureTimer.Start();
        WriteLog("Программа запущена.");
    }

    private static void WriteLog(string message) => Program.WriteLog(message);

    private void OpenLogFolder()
    {
        try
        {
            Directory.CreateDirectory(LogDirectory);
            Process.Start(new ProcessStartInfo { FileName = LogDirectory, UseShellExecute = true });
        }
        catch (Exception ex)
        {
            status.Text = $"Не удалось открыть журнал: {ex.Message}";
        }
    }

    private static bool IsStartupEnabled()
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run", false);
            var value = key?.GetValue("TelegramWindowClicker") as string;
            return !string.IsNullOrWhiteSpace(value);
        }
        catch
        {
            return false;
        }
    }

    private void SetStartupEnabled(bool enabled)
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run", true)
                ?? Registry.CurrentUser.CreateSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run");
            if (key == null)
                throw new InvalidOperationException("Не удалось открыть раздел автозапуска.");

            if (enabled)
            {
                string exePath = Environment.ProcessPath
                    ?? throw new InvalidOperationException("Не удалось определить путь к EXE.");
                key.SetValue("TelegramWindowClicker", $"\"{exePath}\" --tray");
                status.Text = "Автозапуск Windows включён.";
                WriteLog("Автозапуск Windows включён.");
            }
            else
            {
                key.DeleteValue("TelegramWindowClicker", false);
                status.Text = "Автозапуск Windows выключен.";
                WriteLog("Автозапуск Windows выключен.");
            }
        }
        catch (Exception ex)
        {
            status.Text = $"Не удалось изменить автозапуск: {ex.Message}";
            WriteLog($"Ошибка настройки автозапуска: {ex}");
        }
    }

    private void HideToTray()
    {
        Hide();
        ShowInTaskbar = false;
        trayIcon.Visible = true;
    }

    private void RestoreFromTray()
    {
        ShowInTaskbar = true;
        Show();
        WindowState = FormWindowState.Normal;
        Activate();
    }

    private void ExitApplication()
    {
        allowExit = true;
        Close();
    }

    private void HandleFormClosing(object? sender, FormClosingEventArgs e)
    {
        if (!allowExit && e.CloseReason == CloseReason.UserClosing)
        {
            e.Cancel = true;
            HideToTray();
            trayIcon.ShowBalloonTip(1500, "Telegram Window Clicker", "Программа продолжает работать в системном трее.", ToolTipIcon.Info);
            return;
        }

        allowExit = true;
        StopClicking("Программа завершает работу.");
        WriteLog("Программа завершает работу.");
        captureTimer.Stop();
    }

    private static bool IsTelegramProcess(uint processId, out string processName)
    {
        processName = "";
        if (processId == 0 || processId == OwnProcessId) return false;

        try
        {
            using var process = Process.GetProcessById((int)processId);
            processName = process.ProcessName;
            return processName.Equals("Telegram", StringComparison.OrdinalIgnoreCase)
                || processName.Equals("TelegramDesktop", StringComparison.OrdinalIgnoreCase);
        }
        catch
        {
            return false;
        }
    }

    private void RefreshWindows()
    {
        var previous = selectedHwnd;
        windows.Items.Clear();
        var found = new List<WindowItem>();

        EnumWindows((hwnd, _) =>
        {
            if (!IsWindowVisible(hwnd)) return true;

            GetWindowThreadProcessId(hwnd, out uint processId);
            if (!IsTelegramProcess(processId, out string processName)) return true;

            if (!GetClientRect(hwnd, out var r) || r.Right - r.Left < 150 || r.Bottom - r.Top < 120)
                return true;

            var sb = new StringBuilder(512);
            GetWindowText(hwnd, sb, sb.Capacity);
            var title = sb.ToString();
            if (string.IsNullOrWhiteSpace(title)) title = "Telegram Desktop";

            found.Add(new WindowItem { Handle = hwnd, Title = title, ProcessName = processName, ProcessId = processId });
            return true;
        }, IntPtr.Zero);

        foreach (var item in found) windows.Items.Add(item);

        var index = found.FindIndex(x => x.Handle == previous);
        if (index < 0 && found.Count > 0) index = 0;
        if (index >= 0)
        {
            windows.SelectedIndex = index;
            status.Text = $"Найдено окон Telegram: {found.Count}.";
        }
        else
        {
            selectedHwnd = IntPtr.Zero;
            preview.Image = null;
            currentFrame?.Dispose();
            currentFrame = null;
            clickPoint = null;
            pointLabel.Text = "Точка: не выбрана";
            startButton.Enabled = false;
            status.Text = "Telegram Desktop не найден. Открой приложение и нажми «Обновить окна».";
        }
    }

    private void SelectWindow()
    {
        if (running) StopClicking("Окно изменено — остановлено.");
        if (windows.SelectedItem is WindowItem item)
        {
            selectedHwnd = item.Handle;
            selectedProcessId = item.ProcessId;
            selectedProcessName = item.ProcessName;
            selectedWindowTitle = item.Title;
            consecutiveFailures = 0;
            clickPoint = null;
            pointLabel.Text = "Точка: не выбрана";
            startButton.Enabled = false;
            status.Text = "Нажми по нужной точке на предпросмотре.";
            CaptureSelectedWindow();
        }
        else selectedHwnd = IntPtr.Zero;
    }

    private void CaptureSelectedWindow()
    {
        if (selectedHwnd == IntPtr.Zero || !IsWindow(selectedHwnd) || !GetClientRect(selectedHwnd, out var r)) return;
        int w = r.Right - r.Left, h = r.Bottom - r.Top;
        if (w < 1 || h < 1 || w > 8000 || h > 8000) return;

        var bmp = new Bitmap(w, h);
        using (var g = Graphics.FromImage(bmp))
        {
            var hdc = g.GetHdc();
            bool ok;
            try { ok = PrintWindow(selectedHwnd, hdc, PW_RENDERFULLCONTENT); }
            finally { g.ReleaseHdc(hdc); }

            if (!ok)
            {
                bmp.Dispose();
                status.Text = "Windows не смог захватить содержимое окна (PrintWindow).";
                return;
            }
        }

        var old = currentFrame;
        currentFrame = bmp;
        preview.Image = bmp;
        old?.Dispose();
    }

    private void PreviewClicked(object? sender, MouseEventArgs e)
    {
        if (currentFrame == null || preview.ClientSize.Width == 0 || preview.ClientSize.Height == 0) return;
        float scale = Math.Min((float)preview.ClientSize.Width / currentFrame.Width, (float)preview.ClientSize.Height / currentFrame.Height);
        float shownW = currentFrame.Width * scale, shownH = currentFrame.Height * scale;
        float left = (preview.ClientSize.Width - shownW) / 2f, top = (preview.ClientSize.Height - shownH) / 2f;
        float x = (e.X - left) / scale, y = (e.Y - top) / scale;
        if (x < 0 || y < 0 || x >= currentFrame.Width || y >= currentFrame.Height) return;

        clickPoint = new Point((int)x, (int)y);
        pointLabel.Text = $"Точка: {clickPoint.Value.X}, {clickPoint.Value.Y}";
        startButton.Enabled = selectedHwnd != IntPtr.Zero && !running;
        status.Text = "Точка выбрана. Можно запускать.";
    }

    private void StartClicking()
    {
        if (selectedHwnd == IntPtr.Zero || clickPoint == null || !IsSelectedTelegramWindowValid())
        {
            status.Text = "Окно Telegram недоступно. Обнови список окон и выбери его заново.";
            return;
        }

        running = true;
        consecutiveFailures = 0;
        activeIntervalSeconds = (int)interval.Value;
        clickLoopCts?.Cancel();
        clickLoopCts?.Dispose();
        clickLoopCts = new CancellationTokenSource();
        var token = clickLoopCts.Token;

        startButton.Enabled = false;
        stopButton.Enabled = true;
        windows.Enabled = false;
        refreshButton.Enabled = false;
        interval.Enabled = false;
        status.Text = "Запущено. Клики отправляются выбранному окну Telegram.";
        WriteLog($"Цикл запущен. PID={selectedProcessId}, окно={selectedWindowTitle}, точка={clickPoint.Value.X},{clickPoint.Value.Y}, интервал={activeIntervalSeconds}с.");
        _ = ClickLoopAsync(token);
    }

    private async Task ClickLoopAsync(CancellationToken token)
    {
        try
        {
            while (!token.IsCancellationRequested && running)
            {
                if (!SendBackgroundClick())
                    return;

                await Task.Delay(TimeSpan.FromSeconds(activeIntervalSeconds), token);
            }
        }
        catch (OperationCanceledException)
        {
            // Normal stop.
        }
        catch (Exception ex)
        {
            WriteLog($"Критическая ошибка цикла кликов: {ex}");
            SetStatus($"Сбой цикла кликов: {ex.Message}");
            RequestStop("Цикл кликов аварийно остановлен. Подробности — в статусе.");
        }
    }

    private bool IsSelectedTelegramWindowValid()
    {
        if (selectedHwnd == IntPtr.Zero || !IsWindow(selectedHwnd))
            return false;

        GetWindowThreadProcessId(selectedHwnd, out uint actualProcessId);
        if (actualProcessId == 0 || actualProcessId != selectedProcessId)
            return false;

        return IsTelegramProcess(actualProcessId, out string actualName)
            && actualName.Equals(selectedProcessName, StringComparison.OrdinalIgnoreCase);
    }

    private bool TryReattachSelectedWindow()
    {
        var candidates = new List<WindowItem>();

        EnumWindows((hwnd, _) =>
        {
            if (!IsWindowVisible(hwnd))
                return true;

            GetWindowThreadProcessId(hwnd, out uint processId);
            if (!IsTelegramProcess(processId, out string processName)
                || !processName.Equals(selectedProcessName, StringComparison.OrdinalIgnoreCase))
                return true;

            if (!GetClientRect(hwnd, out var rect)
                || rect.Right - rect.Left < 150 || rect.Bottom - rect.Top < 120)
                return true;

            var sb = new StringBuilder(512);
            GetWindowText(hwnd, sb, sb.Capacity);
            var title = string.IsNullOrWhiteSpace(sb.ToString()) ? "Telegram Desktop" : sb.ToString();
            candidates.Add(new WindowItem
            {
                Handle = hwnd,
                Title = title,
                ProcessName = processName,
                ProcessId = processId
            });
            return true;
        }, IntPtr.Zero);

        // First choice: same process instance. If Telegram restarted, only reattach
        // automatically when the title matches uniquely or there is exactly one candidate.
        var sameProcess = candidates.Where(x => x.ProcessId == selectedProcessId).ToList();
        WindowItem? match = sameProcess.Count == 1 ? sameProcess[0] : null;

        if (match == null)
        {
            var sameTitle = candidates
                .Where(x => x.Title.Equals(selectedWindowTitle, StringComparison.OrdinalIgnoreCase))
                .ToList();

            if (sameTitle.Count == 1)
                match = sameTitle[0];
            else if (candidates.Count == 1)
                match = candidates[0];
        }

        if (match == null)
            return false;

        selectedHwnd = match.Handle;
        selectedProcessId = match.ProcessId;
        selectedWindowTitle = match.Title;
        consecutiveFailures = 0;
        WriteLog($"Окно Telegram переподключено: PID={selectedProcessId}, HWND={selectedHwnd}.");
        SetStatus("Окно Telegram переподключено. Продолжаю работу.");
        return true;
    }

    private bool SendBackgroundClick()
    {
        if (!running)
            return false;

        if (!IsSelectedTelegramWindowValid() && !TryReattachSelectedWindow())
        {
            SetStatus("Окно Telegram пока не найдено или найдено несколько подходящих окон. Продолжаю поиск.");
            return true; // Keep the worker alive and retry automatically on the next tick.
        }

        if (clickPoint == null || !GetClientRect(selectedHwnd, out var rect))
        {
            SetStatus("Не удалось прочитать область Telegram. Повторяю проверку.");
            return true;
        }

        var p = clickPoint.Value;
        if (p.X < 0 || p.Y < 0 || p.X >= rect.Right - rect.Left || p.Y >= rect.Bottom - rect.Top)
        {
            RequestStop("Выбранная точка больше не находится внутри окна. Выбери её заново.");
            return false;
        }

        // Resolve the child control geometrically, not with WindowFromPoint.
        // WindowFromPoint sees the foreground app when Telegram is covered.
        var screenPoint = new POINT(p.X, p.Y);
        if (!ClientToScreen(selectedHwnd, ref screenPoint))
        {
            consecutiveFailures++;
            SetStatus($"Не удалось преобразовать координаты ({consecutiveFailures}). Повторяю.");
            return true;
        }

        IntPtr target = selectedHwnd;
        long bestArea = long.MaxValue;
        EnumChildWindows(selectedHwnd, (child, _) =>
        {
            if (!IsWindowVisible(child) || !GetWindowRect(child, out var childRect))
                return true;

            if (screenPoint.X < childRect.Left || screenPoint.X >= childRect.Right
                || screenPoint.Y < childRect.Top || screenPoint.Y >= childRect.Bottom)
                return true;

            long area = (long)(childRect.Right - childRect.Left) * (childRect.Bottom - childRect.Top);
            if (area > 0 && area < bestArea)
            {
                bestArea = area;
                target = child;
            }
            return true;
        }, IntPtr.Zero);

        var targetPoint = screenPoint;
        if (target != selectedHwnd && !ScreenToClient(target, ref targetPoint))
        {
            consecutiveFailures++;
            SetStatus($"Не удалось преобразовать координаты элемента ({consecutiveFailures}). Повторяю.");
            return true;
        }
        if (target == selectedHwnd)
            targetPoint = new POINT(p.X, p.Y);

        IntPtr lp = (IntPtr)(((targetPoint.Y & 0xFFFF) << 16) | (targetPoint.X & 0xFFFF));
        bool move = PostMessage(target, WM_MOUSEMOVE, IntPtr.Zero, lp);
        bool down = PostMessage(target, WM_LBUTTONDOWN, (IntPtr)MK_LBUTTON, lp);
        bool up = PostMessage(target, WM_LBUTTONUP, IntPtr.Zero, lp);

        if (!move || !down || !up)
        {
            consecutiveFailures++;
            WriteLog($"Windows отклонила сообщение мыши. Серия ошибок: {consecutiveFailures}/3.");
            SetStatus($"Windows отклонила сообщение мыши ({consecutiveFailures}/3).");
            if (consecutiveFailures >= 3)
                SetStatus($"Telegram пока не принимает сообщения мыши ({consecutiveFailures} ошибок подряд). Продолжаю повторные попытки.");
            return true; // Keep retrying; a later successful post resets the failure counter.
        }

        consecutiveFailures = 0;
        lastClickAt = DateTime.Now;
        SetStatus($"Сообщения мыши отправлены: {lastClickAt:HH:mm:ss}. Следующая попытка через {activeIntervalSeconds} с.");
        return true;
    }

    private void RequestStop(string message)
    {
        WriteLog($"Запрошена остановка: {message}");
        if (IsDisposed || !IsHandleCreated)
            return;

        try
        {
            if (InvokeRequired)
                BeginInvoke(new Action(() => StopClicking(message)));
            else
                StopClicking(message);
        }
        catch (InvalidOperationException)
        {
            // The form is already closing.
        }
    }

    private void SetStatus(string message)
    {
        if (IsDisposed || !IsHandleCreated) return;
        if (InvokeRequired)
        {
            try { BeginInvoke(new Action(() => { if (!IsDisposed) status.Text = message; })); }
            catch (InvalidOperationException) { }
        }
        else status.Text = message;
    }

    private void StopClicking(string message)
    {
        if (running)
            WriteLog($"Цикл остановлен: {message}");
        running = false;
        clickLoopCts?.Cancel();
        clickLoopCts?.Dispose();
        clickLoopCts = null;
        stopButton.Enabled = false;
        startButton.Enabled = selectedHwnd != IntPtr.Zero && clickPoint != null;
        windows.Enabled = true;
        refreshButton.Enabled = true;
        interval.Enabled = true;
        status.Text = message;
    }
}
