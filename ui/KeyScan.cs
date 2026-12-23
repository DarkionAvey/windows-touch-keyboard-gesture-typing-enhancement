// SPDX-License-Identifier: GPL-3.0-only
using System.Runtime.InteropServices;

namespace GestureEnhancement;

/// <summary>Asks the touch keyboard itself where its letter keys are (src/keys.cpp). An extra for the calibration: when
/// anything about it fails, the words alone do.</summary>
static class KeyScan
{
    [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int Scan([Out] float[] keys, [Out] float[] size);

    /// <summary>The keys as calibrations, "scale_x row0 row1 row2 scale_y y", one for each way to read them; none if it failed.
    /// Takes up to a second or two.</summary>
    public static double[][] Read()
    {
        try
        {
            if (!NativeLibrary.TryLoad(Path.Combine(Background.InstallFolder, "keys.dll"), out var library)) return [];
            try
            {
                var (keys, size) = (new float[26 * 4], new float[2]);
                return Marshal.GetDelegateForFunctionPointer<Scan>(NativeLibrary.GetExport(library, "Scan"))(keys, size) != 0 ? Fit(keys) : [];
            }
            finally { NativeLibrary.Free(library); }
        }
        catch (Exception) { return []; }
    }

    // Swipes seem to be measured as the keyboard is, in its own units from the corner of the keys; on a layout of the usual
    // size that is the same as an area 300 wide and 135 high. Both readings go to the calibration, which keeps what fits.
    private static double[][] Fit(float[] keys)
    {
        var rows = Calibration.Rows.Select(r => r.Select(l => (X: (double)keys[4 * (l - 'a')], Y: (double)keys[4 * (l - 'a') + 1], Width: (double)keys[4 * (l - 'a') + 2], Height: (double)keys[4 * (l - 'a') + 3])).ToArray()).ToArray();
        if (!keys.All(float.IsFinite) || rows.Any(r => r.Any(k => !(k.Width > 4 && k.Height > 4)))) return [];
        double left = rows[0][0].X - rows[0][0].Width / 2, right = rows[0][^1].X + rows[0][^1].Width / 2;
        double top = rows[0][0].Y - rows[0][0].Height / 2, bottom = rows[2][0].Y + rows[2][0].Height / 2;
        if (!(right - left > 40 && bottom - top > 12)) return [];
        return new[] { Fit(rows, 0, 0, 1, 1), Fit(rows, left, top, 300 / (right - left), 135 / (bottom - top)) }.OfType<double[]>().ToArray();
    }

    // Keys that don't lie in three even rows are not a layout the engine can use.
    private static double[]? Fit((double X, double Y, double Width, double Height)[][] rows, double left, double top, double scaleX, double scaleY)
    {
        var at = rows.Select(r => r.Select(k => (X: (k.X - left) * scaleX, Y: (k.Y - top) * scaleY)).ToArray()).ToArray();
        double x = (at[0][^1].X - at[0][0].X) / 270, y = (at[2][0].Y - at[0][0].Y) / 90;  // compared with the usual keys
        if (!(x is > 0.3 and < 8 && y is > 0.3 and < 8)) return null;
        double[] first = new double[3], height = new double[3];
        for (var i = 0; i < 3; i++)
        {
            (first[i], height[i]) = (at[i].Select((k, n) => k.X - 30 * x * n).Average() - x * Calibration.FirstKey[i], at[i].Average(k => k.Y) - y * (22.5 + 45 * i));
            if (Math.Abs(first[i]) > 40 * x || at[i].Where((k, n) => Math.Abs(k.X - x * (Calibration.FirstKey[i] + 30 * n) - first[i]) > 8 * x || Math.Abs(k.Y - y * (22.5 + 45 * i) - height[i]) > 6 * y).Any()) return null;
        }
        if (height.Max() - height.Min() > 12 * y) return null;
        return [x, first[0], first[1], first[2], y, height.Average()];
    }
}
