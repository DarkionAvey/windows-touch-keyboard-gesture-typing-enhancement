// SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;

namespace GestureEnhancement;

/// <summary>Finds out where the keys of the current layout are, from swipes over words that start and end all over the keyboard.</summary>
sealed class Calibration
{
    /// <summary>The first round, and what Improve adds round by round. Of the common words, these leave the least doubt about
    /// where the keys are; after the first four, each round matters less.</summary>
    private static readonly string[][] Rounds = [["call", "all", "plan", "quite"], ["stop", "new", "oil", "week"], ["via", "keep", "album", "who"], ["camp", "low", "again", "pub"]];
    // Before 1.0.6 only the result of these was kept.
    private static readonly string[] Earlier = ["quiz", "zip", "am", "mail", "box", "pan", "calm", "next", "lab", "vows"];
    private const int Kept = 24;  // words; the oldest go first

    internal static readonly string[] Rows = ["qwertyuiop", "asdfghjkl", "zxcvbnm"];
    internal static readonly double[] FirstKey = [15, 30, 45];  // in the engine's units: a key is 30 wide and 45 high

    private readonly List<(char Letter, double X, double Y)> _points = [];  // where the finger was for a letter
    private string _last = "";
    private double[]? _refused;
    private int _seen;

    /// <param name="improve">Adds to the swipes of earlier rounds instead of starting over.</param>
    public Calibration(string layout, bool improve)
    {
        Layout = layout;
        if (improve)
        {
            _points.AddRange(Load(layout));
            var keys = Background.SavedKeys(layout).Split(' ').Select(Number).ToArray();
            if (keys.Length == 6) Keys = [keys];
        }
        Words = Rounds[_points.Count / 2 / 4 % Rounds.Length];
    }

    public string Layout { get; }
    public string[] Words { get; }
    public int Done { get; private set; }
    public string Word => Words[Done];
    public bool Finished => Done == Words.Length;

    private static (int Row, double X, double Y) Key(char letter)
    {
        var row = Array.FindIndex(Rows, r => r.Contains(letter));
        return (row, FirstKey[row] + 30 * Rows[row].IndexOf(letter), 22.5 + 45 * row);
    }

    /// <summary>Takes the swipes made since the last call. True: the next word; false: that wasn't the word; null: no swipe.</summary>
    public bool? Read()
    {
        var lines = Background.CalibrationSwipes();
        var fresh = lines.Skip(_seen).LastOrDefault(l => l != _last);
        _seen = lines.Length;
        if (fresh == null || Finished) return null;
        _last = fresh;
        var parts = fresh.Split(' ');
        if (parts.Length != 5) return null;
        var at = parts[1..].Select(p => double.Parse(p, CultureInfo.InvariantCulture)).ToArray();
        if (parts[0] != Layout) return null;
        var near = Keys.Concat(Usual).Any(c => Near(c, Word[0], at[0], at[1]) && Near(c, Word[^1], at[2], at[3]));
        // The same swipe twice in a row is meant: then the keys of this layout are really somewhere else.
        var again = _refused is { } before && before.Zip(at).All(p => Math.Abs(p.First - p.Second) <= 25);
        _refused = near || again ? null : at;
        if (_refused != null) return false;
        _points.Add((Word[0], at[0], at[1]));
        _points.Add((Word[^1], at[2], at[3]));
        Done++;
        return true;
    }

    private static List<(char, double, double)> Load(string layout)
    {
        var saved = Background.SavedSwipes(layout).Split(' ', StringSplitOptions.RemoveEmptyEntries).Select(p => (p[0], p[1..].Split(',')))
            .Where(p => p.Item2.Length == 2).Select(p => (p.Item1, Number(p.Item2[0]), Number(p.Item2[1]))).ToList();
        if (saved.Count > 0) return saved;
        var c = Background.SavedCalibration(layout).Split(' ').Select(Number).ToArray();
        return c.Length != 6 ? [] : Earlier.SelectMany(w => new[] { w[0], w[^1] }).Select(l => (l, Key(l))).Select(k => (k.l, c[0] * k.Item2.X + c[1 + k.Item2.Row], c[4] * k.Item2.Y + c[5])).ToList();
    }

    public static int SwipedWords(string layout) => Load(layout).Count / 2;

    private static double Number(string text) => double.TryParse(text, CultureInfo.InvariantCulture, out var value) ? value : 0;

    /// <summary>What the keyboard itself said about its keys, in the form that is saved, for each way to read it. Empty: it
    /// couldn't be asked.</summary>
    public double[][] Keys { get; set; } = [];

    // Compact, Default and Gamepad, as the keyboard reported them once. Without a scan, the one closest to the swipes is the
    // starting point.
    private static readonly double[][] Usual = [[1, 0, 0, 0, 1, 0], [2.493, 75.2, 75.2, 75.3, 1.657, 0.1], [2.493, 112.9, 75.5, 38.1, 1.658, 0.1]];

    /// <summary>Scale and offset of each row, by least squares. The weights keep a few shaky swipes from changing much: Windows
    /// passes nearly the same scale whatever the size of the keyboard, while the rows do move from layout to layout. With the
    /// places of the keys known, the words only add how this person's finger lands on them.</summary>
    public void Save()
    {
        if (_points.Count > 2 * Kept) _points.RemoveRange(0, _points.Count - 2 * Kept);
        // Believed only if the swipes agree: otherwise this isn't what Windows measures them on.
        var keys = Keys.MinBy(Miss);
        var usual = Usual.MinBy(Miss)!;
        if (keys != null && Miss(keys) > Miss(usual) + 3) keys = null;
        var values = Fit(keys ?? usual, keys != null);
        Background.SaveCalibration(Layout, Join(values), string.Join(' ', _points.Select(p => string.Create(CultureInfo.InvariantCulture, $"{p.Letter}{p.X:0},{p.Y:0}"))),
            keys == null ? null : Join(keys));

        static string Join(double[] values) => string.Join(' ', values.Select(v => v.ToString("0.###", CultureInfo.InvariantCulture)));
    }

    // Where a calibration expects a letter.
    private static (double X, double Y) Place(double[] c, char letter)
    {
        var key = Key(letter);
        return (c[0] * key.X + c[1 + key.Row], c[4] * key.Y + c[5]);
    }

    private static bool Near(double[] c, char letter, double x, double y) => Math.Abs(x - Place(c, letter).X) <= 60 * c[0] && Math.Abs(y - Place(c, letter).Y) <= 55 * c[4];

    // How far the swipes usually are from there, in the usual units.
    private double Miss(double[] c) => Math.Sqrt(_points.Average(p => Math.Pow((p.X - Place(c, p.Letter).X) / c[0], 2) + Math.Pow((p.Y - Place(c, p.Letter).Y) / c[4], 2)));

    private double[] Fit(double[] start, bool sure)
    {
        const double noise = 10;
        var (offsetX, offsetY, scale) = sure ? (3.0, 3.0, 0.01) : (15.0, 6.0, 0.05);
        // Fingers lift less exactly than they land, often past the key, so the last letters count less.
        var points = _points.Select((p, i) => (At: p, Key: Key(p.Letter), From: Place(start, p.Letter), Trust: i % 2 == 0 ? 1 : 0.65)).ToList();
        var x = Solve(4, points.Select(p => (Row(p.Key.X - 150, p.Key.Row).Select(f => f * p.Trust).ToArray(), (p.At.X - p.From.X) * p.Trust)), [Weight(scale), Weight(offsetX), Weight(offsetX), Weight(offsetX)]);
        var y = Solve(2, points.Select(p => (new[] { (p.Key.Y - 67.5) * p.Trust, p.Trust }, (p.At.Y - p.From.Y) * p.Trust)), [Weight(scale), Weight(offsetY)]);
        // The engine scales from the corner, not from the middle.
        return [start[0] + x[0], start[1] + x[1] - 150 * x[0], start[2] + x[2] - 150 * x[0], start[3] + x[3] - 150 * x[0], start[4] + y[0], start[5] + y[1] - 67.5 * y[0]];

        static double Weight(double expected) => noise * noise / (expected * expected);
        static double[] Row(double x, int row) => [x, row == 0 ? 1 : 0, row == 1 ? 1 : 0, row == 2 ? 1 : 0];
    }

    private static double[] Solve(int n, IEnumerable<(double[] Factors, double Value)> equations, double[] weights)
    {
        var m = new double[n, n + 1];
        for (var i = 0; i < n; i++) m[i, i] = weights[i];
        foreach (var (f, value) in equations)
            for (var i = 0; i < n; i++)
            {
                for (var j = 0; j < n; j++) m[i, j] += f[i] * f[j];
                m[i, n] += f[i] * value;
            }
        for (var i = 0; i < n; i++)  // the weights make the diagonal positive, so no pivoting
            for (var k = 0; k < n; k++)
            {
                if (k == i) continue;
                var part = m[k, i] / m[i, i];
                for (var j = i; j <= n; j++) m[k, j] -= part * m[i, j];
            }
        return Enumerable.Range(0, n).Select(i => m[i, n] / m[i, i]).ToArray();
    }
}
