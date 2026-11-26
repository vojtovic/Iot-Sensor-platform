
using Domain;
using Infrastructure.Persistence;
using Microsoft.EntityFrameworkCore;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Hosting;
using Microsoft.Extensions.Logging;
using Microsoft.Extensions.Configuration;

namespace Ingest;

public class PendingCleanupWorker(
    ILogger<PendingCleanupWorker> logger,
    IServiceScopeFactory scopeFactory,
    IConfiguration config
) : BackgroundService
{
    protected override async Task ExecuteAsync(CancellationToken ct)
    {
        using var timer = new PeriodicTimer(TimeSpan.FromHours(1));
        while (await timer.WaitForNextTickAsync(ct))
        {
            var cutoff = DateTimeOffset.UtcNow - TimeSpan.FromHours(config.GetValue<int>("Claim:HoursBeforeDelete"));
            using var scope = scopeFactory.CreateScope();
            var iot = scope.ServiceProvider.GetRequiredService<AppDbContext>();
            try
            {


                var deleted = await iot
                            .Devices.Where(d => d.Status == DeviceStatus.Pending && d.LastSeenAt < cutoff)
                            .ExecuteDeleteAsync(ct);
                if (deleted > 0)
                {


                    logger.LogInformation("Cleaned up {deleted} devices", deleted);
                }
            }
            catch (OperationCanceledException ex)
            {

                logger.LogInformation(ex, "Cancelation Exception");
            }
            catch (Exception ex)
            {

                logger.LogError(ex, "Error in PendingCleanupWorker.");
            }
        }

    }
}
