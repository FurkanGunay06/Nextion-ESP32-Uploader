using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Data;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Ports;
using System.Linq;
using System.Net.Sockets;
using System.Text;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace NextionOTA
{
    public partial class Form1 : Form
    {
        private const string UPLOAD_BAUD_RATE = "921600"; // Options: "115200" (Safe), "921600" (Fast)
        private const int TCP_PORT = 23;
        private const int CHUNK_SIZE = 4096; // 4KB is optimal for Nextion flash writing
        private const int TCP_TIMEOUT = 20000; // 20 Seconds
        public Form1()
        {
            InitializeComponent();
        }

        private void tableLayoutPanel1_Paint(object sender, PaintEventArgs e)
        {

        }

        private void Form1_Load(object sender, EventArgs e)
        {
            RefreshSerialPorts();
        }

        private void btnBrowse_Click(object sender, EventArgs e)
        {
            openFileDialog1.Filter = "Nextion TFT Files|*.tft";
            if (openFileDialog1.ShowDialog() == DialogResult.OK)
            {
                txtFilePath.Text = openFileDialog1.FileName;
            }
        }
        // --- OTA UPLOAD PROCESS (CORE LOGIC) ---
        private async void btnUpload_Click(object sender, EventArgs e)
        {
            string tftFilePath = txtFilePath.Text;

            // 1. Validation
            if (string.IsNullOrEmpty(tftFilePath) || !File.Exists(tftFilePath))
            {
                MessageBox.Show("Please select a valid .tft firmware file.", "File Error", MessageBoxButtons.OK, MessageBoxIcon.Error);
                return;
            }

            if (lstDevices.Items.Count == 0)
            {
                MessageBox.Show("No devices found! Please configure via USB or add IP manually.", "Device Error", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }

            // 2. Lock UI
            btnUpload.Enabled = false;
            btnConfigUSB.Enabled = false;

            try
            {
                // 3. Read File
                byte[] fileBytes = File.ReadAllBytes(tftFilePath);
                long totalBytes = fileBytes.Length;
                LogMessage($"[SYSTEM] File Loaded: {totalBytes} bytes. Targeting {lstDevices.Items.Count} device(s)...");

                // 4. Create Tasks for Parallel Upload
                List<Task<bool>> allTasks = new List<Task<bool>>();

                foreach (string ip in lstDevices.Items)
                {
                    if (ip.Length > 6) // Basic IP check
                    {
                        allTasks.Add(UploadToDeviceAsync(ip, fileBytes, totalBytes));
                    }
                }

                // 5. Execute All Tasks
                bool[] results = await Task.WhenAll(allTasks);

                // 6. Report Results
                int success = results.Count(r => r == true);
                int fail = results.Count(r => r == false);

                MessageBox.Show($"Operation Complete!\nSuccess: {success}\nFailed: {fail}", "Report", MessageBoxButtons.OK, MessageBoxIcon.Information);
            }
            catch (Exception ex)
            {
                MessageBox.Show($"Critical Error: {ex.Message}", "Error", MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
            finally
            {
                btnUpload.Enabled = true;
                btnConfigUSB.Enabled = true;
            }
        }
        /// <summary>
        /// Handles the TCP connection and flow-controlled data transfer to the ESP32.
        /// </summary>
        private async Task<bool> UploadToDeviceAsync(string ip, byte[] fileBytes, long totalBytesToSend)
        {
            int maxRetries = 10;
            int currentRetry = 0;

            while (currentRetry < maxRetries)
            {
                currentRetry++;
                try
                {
                    if (currentRetry > 1)
                        LogMessage($"[{ip}] Retry attempt ({currentRetry}/{maxRetries})...");

                    using (TcpClient client = new TcpClient())
                    {
                        // A. Connection
                        var connectTask = client.ConnectAsync(ip, TCP_PORT);
                        if (await Task.WhenAny(connectTask, Task.Delay(8000)) != connectTask)
                        {
                            throw new Exception("Connection Timeout (Device unreachable).");
                        }

                        await Task.Delay(500); // Stabilization delay

                        using (NetworkStream stream = client.GetStream())
                        {
                            stream.ReadTimeout = TCP_TIMEOUT;
                            stream.WriteTimeout = TCP_TIMEOUT;

                            var writer = new StreamWriter(stream, Encoding.ASCII) { AutoFlush = true, NewLine = "\n" };
                            var reader = new StreamReader(stream, Encoding.ASCII);

                            // B. Handshake (Send 'whmi-wri' command)
                            await writer.WriteLineAsync($"whmi-wri {totalBytesToSend},{UPLOAD_BAUD_RATE},0");

                            // C. Wait for ESP32/Nextion Ready Signal
                            string resp = await reader.ReadLineAsync();
                            if (resp == null || !resp.Contains("READY_FOR_DATA"))
                            {
                                throw new Exception("Handshake Failed (ESP32 did not respond with READY).");
                            }

                            LogMessage($"[{ip}] Connection Established! Sending data...");

                            // D. Data Transfer (Chunked)
                            int bytesSent = 0;
                            while (bytesSent < totalBytesToSend)
                            {
                                int toSend = Math.Min(CHUNK_SIZE, (int)(totalBytesToSend - bytesSent));
                                await stream.WriteAsync(fileBytes, bytesSent, toSend);
                                bytesSent += toSend;

                                // Optional: Add a tiny delay here if using 921600 baud on poor hardware
                                // await Task.Delay(5); 
                            }

                            // E. Final Confirmation
                            // Nextion flash writing takes time, increase timeout significantly here.
                            stream.ReadTimeout = 900000; // 15 Minutes max

                            while (true)
                            {
                                string finalResp = await reader.ReadLineAsync();

                                if (finalResp == null) throw new Exception("Connection closed before final confirmation.");

                                LogMessage($"[{ip}] [ESP-Response]: {finalResp.Trim()}");

                                if (finalResp.Contains("UPLOAD_OK"))
                                {
                                    LogMessage($"[{ip}] ✅ FIRMWARE UPDATE SUCCESSFUL!");
                                    return true;
                                }

                                if (finalResp.Contains("FILE_RECEIVED_OK"))
                                {
                                    LogMessage($"[{ip}] File received. Writing to Flash memory...");
                                }
                            }
                        }
                    }
                }
                catch (Exception ex)
                {
                    LogMessage($"[{ip}] ERROR ({currentRetry}/{maxRetries}): {ex.Message}");
                    await Task.Delay(1500); // Wait before retry
                }
            }

            LogMessage($"[{ip}] ❌ FAILED: Could not update device after {maxRetries} attempts.");
            return false;
        }

        private void btnConfigUSB_Click(object sender, EventArgs e)
        {
            if (string.IsNullOrEmpty(cmbPorts.Text))
            {
                MessageBox.Show("Please select a COM Port.", "Warning", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }

            string selectedPort = cmbPorts.Text;
            string ssid = txtSSID.Text.Trim();
            string pass = txtPass.Text.Trim();

            if (string.IsNullOrEmpty(ssid)) { MessageBox.Show("Please enter an SSID."); return; }

            LogMessage($"--- SENDING CONFIG TO {selectedPort} ---");

            try
            {
                using (SerialPort serial = new SerialPort(selectedPort, 115200))
                {
                    serial.DtrEnable = true;
                    serial.RtsEnable = true;
                    serial.ReadTimeout = 5000;

                    serial.Open();
                    System.Threading.Thread.Sleep(500);

                    // Send Config Command
                    string cmd = $"CONFIG:{ssid},{pass}";
                    serial.WriteLine(cmd);
                    LogMessage($"Config sent. Waiting for IP address...");

                    // Wait for IP Response
                    Stopwatch sw = Stopwatch.StartNew();
                    bool found = false;

                    while (sw.ElapsedMilliseconds < 10000)
                    {
                        try
                        {
                            if (serial.BytesToRead > 0)
                            {
                                string line = serial.ReadLine();
                                LogMessage($"[ESP]: {line.Trim()}");

                                if (line.Contains("IP:"))
                                {
                                    string ip = line.Replace("IP:", "").Trim();
                                    if (!lstDevices.Items.Contains(ip))
                                    {
                                        lstDevices.Items.Add(ip);
                                        LogMessage($"✅ DEVICE ADDED: {ip}");
                                    }
                                    else { LogMessage($"ℹ️ IP already exists: {ip}"); }
                                    found = true;
                                    break;
                                }
                            }
                        }
                        catch { }
                        Application.DoEvents();
                    }

                    if (!found) LogMessage("❌ Timeout. No IP received from device.");
                    serial.Close();
                }
            }
            catch (Exception ex) { LogMessage($"PORT ERROR: {ex.Message}"); }
        }
        private void LogMessage(string message)
        {
            if (txtStatus.InvokeRequired)
            {
                txtStatus.Invoke(new Action(() => LogMessage(message)));
                return;
            }
            txtStatus.AppendText(message + Environment.NewLine);
        }

        private void btnRefreshPorts_Click(object sender, EventArgs e)
        {
            RefreshSerialPorts();
        }
        private void RefreshSerialPorts()
        {
            cmbPorts.Items.Clear();
            string[] ports = SerialPort.GetPortNames();
            if (ports.Length > 0)
            {
                cmbPorts.Items.AddRange(ports);
                cmbPorts.SelectedIndex = 0;
            }
        }
        // --- FIRMWARE FLASHING (esptool) ---s
        private void btnFlashFirmware_Click(object sender, EventArgs e)
        {
            if (string.IsNullOrEmpty(cmbPorts.Text)) { MessageBox.Show("Select Port!"); return; }

            string port = cmbPorts.Text;
            btnFlashFirmware.Enabled = false;
            btnReset.Enabled = false;

            // Flash Main Firmware
            RunFlashProcess(port, "FLASH MAIN FIRMWARE",
                Properties.Resources.bootloader_wifi,
                Properties.Resources.partitions_wifi,
                Properties.Resources.boot_app0_wifi,
                Properties.Resources.firmware_wifi
            );
        }

        private void btnReset_Click(object sender, EventArgs e)
        {
            if (string.IsNullOrEmpty(cmbPorts.Text)) { MessageBox.Show("Select Port!"); return; }

            string port = cmbPorts.Text;

            DialogResult dr = MessageBox.Show(
                "This will wipe Wi-Fi credentials from the device.\nAre you sure?",
                "Factory Reset",
                MessageBoxButtons.YesNo,
                MessageBoxIcon.Warning);

            if (dr == DialogResult.Yes)
            {
                btnFlashFirmware.Enabled = false;
                btnReset.Enabled = false;

                // Flash Reset Utility
                RunFlashProcess(port, "FLASH RESET UTILITY",
                    Properties.Resources.bootloader_reset,
                    Properties.Resources.partitions_reset,
                    Properties.Resources.boot_app0_reset,
                    Properties.Resources.firmware_reset
                );
            }
        }

        private void RunFlashProcess(string port, string processName, byte[] bootloader, byte[] partitions, byte[] bootApp, byte[] firmware)
        {
            LogMessage($"--- STARTING: {processName} @ {port} ---");

            Task.Run(() =>
            {
                string tempPath = Path.GetTempPath();
                string pathEsptool = Path.Combine(tempPath, "esptool.exe");

                string pathBoot = Path.Combine(tempPath, "bootloader.bin");
                string pathPart = Path.Combine(tempPath, "partitions.bin");
                string pathApp = Path.Combine(tempPath, "boot_app.bin");
                string pathFirm = Path.Combine(tempPath, "firmware.bin");

                try
                {
                    // 1. Extract Resources
                    File.WriteAllBytes(pathEsptool, Properties.Resources.esptool);
                    File.WriteAllBytes(pathBoot, bootloader);
                    File.WriteAllBytes(pathPart, partitions);
                    File.WriteAllBytes(pathApp, bootApp);
                    File.WriteAllBytes(pathFirm, firmware);

                    // 2. Configure esptool arguments
                    // NOTE: "auto" detects chip type. Bootloader address 0x1000 is standard for ESP32 WROOM.
                    // If using ESP32-S3, bootloader address typically changes to 0x0.
                    string chipType = "auto";

                    string arguments = string.Format(
                        "--chip {0} --port {1} --baud 460800 --before default_reset --after hard_reset write_flash -z --flash_mode dio --flash_freq 40m --flash_size detect " +
                        "0x1000 \"{2}\" 0x8000 \"{3}\" 0xe000 \"{4}\" 0x10000 \"{5}\"",
                        chipType, port, pathBoot, pathPart, pathApp, pathFirm
                    );

                    // 3. Execution
                    ProcessStartInfo psi = new ProcessStartInfo(pathEsptool, arguments);
                    psi.UseShellExecute = false;
                    psi.RedirectStandardOutput = true;
                    psi.RedirectStandardError = true;
                    psi.CreateNoWindow = true;
                    psi.WorkingDirectory = tempPath;

                    using (Process p = Process.Start(psi))
                    {
                        p.OutputDataReceived += (s, line) => { if (line.Data != null) LogMessage("ESP: " + line.Data); };
                        p.ErrorDataReceived += (s, line) => { if (line.Data != null) LogMessage("LOG: " + line.Data); };

                        p.BeginOutputReadLine();
                        p.BeginErrorReadLine();
                        p.WaitForExit();

                        if (p.ExitCode == 0)
                        {
                            LogMessage($"\n>>> {processName} SUCCESSFUL! <<<");
                            if (processName.Contains("RESET"))
                            {
                                LogMessage("INFO: Device is now in Reset Mode (LED Blinking).");
                                LogMessage("INFO: You must flash MAIN FIRMWARE to resume operation.");
                            }
                        }
                        else
                        {
                            LogMessage($"\n!!! ERROR (Exit Code: {p.ExitCode}) !!!");
                            LogMessage("Tip: Did you try holding the BOOT button?");
                        }
                    }
                }
                catch (Exception ex)
                {
                    LogMessage("CRITICAL ERROR: " + ex.Message);
                }
                finally
                {
                    this.Invoke(new Action(() => {
                        btnFlashFirmware.Enabled = true;
                        btnReset.Enabled = true;
                    }));
                }
            });
        }

    }
}
