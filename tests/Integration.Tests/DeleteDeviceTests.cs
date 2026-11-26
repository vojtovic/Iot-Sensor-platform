using System.Net;
using System.Security.Claims;
using System.Text.Encodings.Web;
using Domain;
using Infrastructure;
using Infrastructure.Messaging;
using Infrastructure.Persistence;
using Ingest;
using Microsoft.AspNetCore.Authentication;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Mvc.Testing;
using Microsoft.AspNetCore.TestHost;
using Microsoft.EntityFrameworkCore;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.DependencyInjection.Extensions;
using Microsoft.Extensions.Hosting;
using Microsoft.Extensions.Logging;
using Microsoft.Extensions.Options;
using Testcontainers.PostgreSql;

namespace Integration.Tests;

// One TimescaleDB container per test class (same image as docker-compose); needs Docker running.
public class TimescaleFixture : IAsyncLifetime
{
    public PostgreSqlContainer Db { get; } =
        new PostgreSqlBuilder()
            .WithImage("timescale/timescaledb-ha:pg18")
            .WithDatabase("timescaledb_iot")
            .Build();

    public Task InitializeAsync() => Db.StartAsync();

    public Task DisposeAsync() => Db.DisposeAsync().AsTask();
}

// Runs the real API against a real DB; broker and MQTT are fakes, background workers are off.
// Tests share the DB, so each one only checks the devices it created itself.
public class DeleteDeviceTests : IClassFixture<TimescaleFixture>, IDisposable
{
    private readonly FakeProvisioner _provisioner = new();
    private readonly FakeMqttBus _mqtt = new();
    private readonly WebApplicationFactory<Program> _factory;
    private readonly HttpClient _client;

    public DeleteDeviceTests(TimescaleFixture db)
    {
        _factory = new WebApplicationFactory<Program>().WithWebHostBuilder(b =>
        {
            b.UseSetting("ConnectionStrings:iot", db.Db.GetConnectionString());
            b.UseSetting("Admin:Email", "admin@test.local");
            b.UseSetting("Admin:Password", "Test123!pass");
            b.ConfigureTestServices(s =>
            {
                // workers from Ingest would connect to a real broker
                var workers = s.Where(d =>
                        d.ServiceType == typeof(IHostedService)
                        && d.ImplementationType?.Assembly == typeof(ClaimWorker).Assembly
                    )
                    .ToList();
                foreach (var w in workers)
                    s.Remove(w);

                s.RemoveAll<IDeviceProvisioner>();
                s.AddSingleton<IDeviceProvisioner>(_provisioner);
                s.RemoveAll<IMqttBus>();
                s.AddSingleton<IMqttBus>(_mqtt);

                s.AddAuthentication()
                    .AddScheme<AuthenticationSchemeOptions, AdminHeaderAuth>(AdminHeaderAuth.Scheme, null);
                s.Configure<AuthenticationOptions>(o =>
                {
                    o.DefaultScheme = AdminHeaderAuth.Scheme;
                    o.DefaultAuthenticateScheme = AdminHeaderAuth.Scheme;
                    o.DefaultChallengeScheme = AdminHeaderAuth.Scheme;
                });
            });
        });
        _client = _factory.CreateClient();
        _client.DefaultRequestHeaders.Add(AdminHeaderAuth.Header, "1");
    }

    public void Dispose() => _factory.Dispose();

    private static string Url(int id) => $"/api/v1/devices/{id}/delete";

    // HardwareId is unique and the DB is shared, so every device gets a fresh one
    private async Task<Device> AddDevice(DeviceStatus status, bool withSensor = false)
    {
        using var scope = _factory.Services.CreateScope();
        var db = scope.ServiceProvider.GetRequiredService<AppDbContext>();
        var device = new Device { HardwareId = $"esp-{Guid.NewGuid():N}", Status = status };
        if (withSensor)
        {
            var type = await db.SensorTypes.FirstAsync(); // seeded by migrations
            device.Sensors.Add(new Sensor { Channel = "t1", SensorTypeId = type.Id });
        }
        db.Devices.Add(device);
        await db.SaveChangesAsync();
        return device;
    }

    private async Task<bool> Exists(int id)
    {
        using var scope = _factory.Services.CreateScope();
        var db = scope.ServiceProvider.GetRequiredService<AppDbContext>();
        return await db.Devices.AnyAsync(d => d.Id == id);
    }

    [Fact]
    public async Task Without_login_returns_401_and_keeps_device()
    {
        var d = await AddDevice(DeviceStatus.Approved);
        var anonymous = _factory.CreateClient();

        var res = await anonymous.DeleteAsync(Url(d.Id));

        Assert.Equal(HttpStatusCode.Unauthorized, res.StatusCode);
        Assert.True(await Exists(d.Id));
        Assert.Empty(_provisioner.Deleted);
    }

    [Fact]
    public async Task Unknown_device_returns_404()
    {
        var res = await _client.DeleteAsync(Url(int.MaxValue));

        Assert.Equal(HttpStatusCode.NotFound, res.StatusCode);
        Assert.Empty(_provisioner.Deleted);
        Assert.Empty(_mqtt.Published);
    }

    [Theory]
    [InlineData(DeviceStatus.Pending)]
    [InlineData(DeviceStatus.Rejected)]
    public async Task Device_without_broker_account_is_deleted_without_touching_broker(DeviceStatus status)
    {
        var d = await AddDevice(status);

        var res = await _client.DeleteAsync(Url(d.Id));

        Assert.Equal(HttpStatusCode.NoContent, res.StatusCode);
        Assert.False(await Exists(d.Id));
        Assert.Empty(_provisioner.Deleted);
        Assert.Empty(_mqtt.Published);
    }

    [Theory]
    [InlineData(DeviceStatus.Approved)]
    [InlineData(DeviceStatus.Disabled)]
    public async Task Device_with_broker_account_is_removed_from_broker_retained_config_and_db(DeviceStatus status)
    {
        var d = await AddDevice(status);

        var res = await _client.DeleteAsync(Url(d.Id));

        Assert.Equal(HttpStatusCode.NoContent, res.StatusCode);
        Assert.False(await Exists(d.Id));
        Assert.Equal([d.HardwareId], _provisioner.Deleted);
        var msg = Assert.Single(_mqtt.Published);
        Assert.Equal(($"iot/v1/{d.HardwareId}/config", "", true), msg);
    }

    [Fact]
    public async Task Broker_failure_returns_502_and_keeps_device_and_config()
    {
        _provisioner.Succeeds = false;
        var d = await AddDevice(DeviceStatus.Approved);

        var res = await _client.DeleteAsync(Url(d.Id));

        Assert.Equal(HttpStatusCode.BadGateway, res.StatusCode);
        Assert.True(await Exists(d.Id));
        Assert.Empty(_mqtt.Published);
    }

    [Fact]
    public async Task Deleting_twice_returns_404_the_second_time()
    {
        var d = await AddDevice(DeviceStatus.Approved);

        var first = await _client.DeleteAsync(Url(d.Id));
        var second = await _client.DeleteAsync(Url(d.Id));

        Assert.Equal(HttpStatusCode.NoContent, first.StatusCode);
        Assert.Equal(HttpStatusCode.NotFound, second.StatusCode);
        Assert.Single(_provisioner.Deleted);
    }

    [Fact]
    public async Task Other_devices_stay()
    {
        var target = await AddDevice(DeviceStatus.Approved);
        var other = await AddDevice(DeviceStatus.Approved);

        await _client.DeleteAsync(Url(target.Id));

        Assert.False(await Exists(target.Id));
        Assert.True(await Exists(other.Id));
        Assert.Equal([target.HardwareId], _provisioner.Deleted);
    }

    [Fact]
    public async Task Sensors_of_deleted_device_are_removed_by_cascade()
    {
        var d = await AddDevice(DeviceStatus.Approved, withSensor: true);

        await _client.DeleteAsync(Url(d.Id));

        using var scope = _factory.Services.CreateScope();
        var db = scope.ServiceProvider.GetRequiredService<AppDbContext>();
        Assert.False(await db.Sensors.AnyAsync(x => x.DeviceId == d.Id));
    }
}

public class FakeProvisioner : IDeviceProvisioner
{
    public bool Succeeds { get; set; } = true;
    public List<string> Deleted { get; } = [];

    public Task<bool> DeleteDeviceProv(string username, CancellationToken ct)
    {
        if (Succeeds)
            Deleted.Add(username);
        return Task.FromResult(Succeeds);
    }

    public Task<bool> CreateDeviceClientAsync(string u, string p, CancellationToken ct) => Task.FromResult(Succeeds);
    public Task<bool> SetDevicePasswordAsync(string u, string p, CancellationToken ct) => Task.FromResult(Succeeds);
    public Task<bool> DisableDevice(string u, CancellationToken ct) => Task.FromResult(Succeeds);
    public Task<bool> EnableDevice(string u, CancellationToken ct) => Task.FromResult(Succeeds);
}

public class FakeMqttBus : IMqttBus
{
    public List<(string Topic, string Payload, bool Retain)> Published { get; } = [];

    public Task PublishAsync(string topic, string payload, CancellationToken ct, bool retain = false)
    {
        Published.Add((topic, payload, retain));
        return Task.CompletedTask;
    }

    public Task SubscribeAsync(string topicFilter, Func<MqttMessage, Task> handler, CancellationToken ct) =>
        Task.CompletedTask;
}

// Logs in as Admin when the request carries the test header; otherwise anonymous.
public class AdminHeaderAuth(
    IOptionsMonitor<AuthenticationSchemeOptions> options,
    ILoggerFactory logger,
    UrlEncoder encoder
) : AuthenticationHandler<AuthenticationSchemeOptions>(options, logger, encoder)
{
    public const string Scheme = "Test";
    public const string Header = "X-Test-Admin";

    protected override Task<AuthenticateResult> HandleAuthenticateAsync()
    {
        if (!Request.Headers.ContainsKey(Header))
            return Task.FromResult(AuthenticateResult.NoResult());
        var identity = new ClaimsIdentity([new Claim(ClaimTypes.Name, "admin"), new Claim(ClaimTypes.Role, "Admin")], Scheme);
        return Task.FromResult(AuthenticateResult.Success(new AuthenticationTicket(new ClaimsPrincipal(identity), Scheme)));
    }
}
