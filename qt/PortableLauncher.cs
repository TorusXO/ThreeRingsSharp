using System;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

internal static class PortableLauncher
{
    [STAThread]
    private static int Main(string[] args)
    {
        try
        {
            string cache = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "ThreeRingsStudio", "portable");
            string destination = Path.Combine(cache, PackageIdentity.Id);
            if (!Directory.Exists(destination))
            {
                if (args.Length == 0) ShowSetup(destination);
                else Extract(destination);
            }

            var start = new ProcessStartInfo(Path.Combine(destination, "ThreeRingsStudio.exe"))
            {
                Arguments = string.Join(" ", args.Select(QuoteArgument)),
                UseShellExecute = false
            };
            using (Process client = Process.Start(start))
            {
                client.WaitForExit();
                return client.ExitCode;
            }
        }
        catch (Exception error)
        {
            string message = "Could not start ThreeRings Studio. " + error.Message;
            if (args.Length == 0) MessageBox.Show(message, "ThreeRings Studio", MessageBoxButtons.OK, MessageBoxIcon.Error);
            else Console.Error.WriteLine(message);
            return 1;
        }
    }

    private static void Extract(string destination)
    {
        using (var mutex = new Mutex(false, @"Local\ThreeRingsStudio-" + PackageIdentity.Id))
        {
            try { mutex.WaitOne(); }
            catch (AbandonedMutexException) { } // The previous launch exited before publishing the cache.
            try
            {
                if (Directory.Exists(destination)) return;
                Directory.CreateDirectory(Path.GetDirectoryName(destination));
                string staging = destination + ".extracting-" + Guid.NewGuid().ToString("N");
                Directory.CreateDirectory(staging);
                try
                {
                    using (Stream payload = Assembly.GetExecutingAssembly().GetManifestResourceStream("ThreeRingsStudio.zip"))
                    using (var archive = new ZipArchive(payload, ZipArchiveMode.Read))
                        archive.ExtractToDirectory(staging);

                    Directory.Move(staging, destination);
                }
                finally
                {
                    if (Directory.Exists(staging)) Directory.Delete(staging, true);
                }
            }
            finally { mutex.ReleaseMutex(); }
        }
    }

    private static void ShowSetup(string destination)
    {
        Application.EnableVisualStyles();
        Exception failure = null;
        using (var window = new Form
        {
            Text = "ThreeRings Studio", StartPosition = FormStartPosition.CenterScreen,
            FormBorderStyle = FormBorderStyle.FixedDialog, ControlBox = false, Width = 400, Height = 100
        })
        {
            window.Controls.Add(new ProgressBar { Dock = DockStyle.Bottom, Style = ProgressBarStyle.Marquee });
            window.Controls.Add(new Label { Dock = DockStyle.Top, TextAlign = System.Drawing.ContentAlignment.MiddleCenter,
                Text = "Preparing the bundled tools for the first launch…", Height = 30 });
            window.Shown += async (sender, eventArgs) =>
            {
                try { await Task.Run(() => Extract(destination)); }
                catch (Exception error) { failure = error; }
                finally { window.Close(); }
            };
            Application.Run(window);
        }
        if (failure != null) throw failure;
    }

    private static string QuoteArgument(string argument)
    {
        // Windows argument parsing doubles backslashes before a quote and at the end of a quoted argument.
        string escaped = Regex.Replace(argument, @"(\\*)""", "$1$1\\\"");
        return "\"" + Regex.Replace(escaped, @"\\+$", "$0$0") + "\"";
    }
}
