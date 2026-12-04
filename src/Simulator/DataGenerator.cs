namespace Simulator;



using System;

public class DataGenerator
{
    // random walk, so a deadband actually filters something
    public double NextValue(double previous, double Min, double Max, double variance)
    {
        var value = previous + (Random.Shared.NextDouble() * 2 - 1) * variance;
        return Math.Round(Math.Clamp(value, Min, Max), 3);
    }

    // occasional bad value for the validator; not stored as walk state
    public double WithOutlier(double value)
    {
        return Random.Shared.Next(100) == 0 ? 10000 : value;
    }

    public string? GenerateStatus()
    {
        if (Random.Shared.Next(150) == 0)
        {
            return "error";
        }
        else
        {
            return null;
        }
    }
}
