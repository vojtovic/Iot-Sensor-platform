namespace Simulator;

using System;
using System.Buffers;
using System.Diagnostics;
using System.Net.Security;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Threading.Tasks;
using Domain;
using MQTTnet;
using MQTTnet.Protocol;

public record Reading(string Channel, double Value, string? Status);

public class Message
{
    public DateTimeOffset Ts { get; set; }
    public int Seq { get; set; }
    public List<Reading> Readings { get; set; } = new();
};

public record SimChannel(string Channel, string Type, double Min, double Max, double Variance);

class ChannelState(SimChannel def)
{
    public SimChannel Def { get; } = def;
    public double Value { get; set; } = def.Min + Random.Shared.NextDouble() * (def.Max - def.Min);
    public double? LastSentValue { get; set; }
    public DateTimeOffset? LastSentAt { get; set; }
    public DateTimeOffset NextDue { get; set; } = DateTimeOffset.MinValue;
}

public class VirtualDevice(string hardwareId, IReadOnlyList<SimChannel> channels)
{
    public int Sent { get; private set; }
    public int Failed { get; private set; }
    public int Measurements { get; private set; }
    public bool Connected { get; private set; }
    private int i = 0;
    public List<double> Times = new List<double>();
    private readonly List<ChannelState> states = channels.Select(c => new ChannelState(c)).ToList();

    // written by the MQTT receive handler, read by the send loop; swapped as a whole object
    private volatile ConfigMessage? config;
    private volatile ConfigMessage? pendingAck;
    private int appliedVersion;

    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
    };

    private string? Serializer(int defaultInterval)
    {
        var generator = new DataGenerator();
        var cfg = config;
        var now = DateTimeOffset.UtcNow;
        if (cfg is not null && cfg.Version != appliedVersion)
        {
            // new intervals take effect now, not after the old interval runs out
            appliedVersion = cfg.Version;
            foreach (var s in states)
            {
                s.NextDue = now;
            }
        }
        var readings = new List<Reading>();
        foreach (var s in states)
        {
            var sc = cfg?.Channels?.Sensors.FirstOrDefault(c => c.Channel == s.Def.Channel);
            if (sc is { Enabled: false } || now < s.NextDue)
            {
                continue;
            }
            // configs stored before per-channel intervals deserialize with 0
            s.NextDue = now.AddSeconds(sc is { Interval: > 0 } ? sc.Interval : defaultInterval);
            s.Value = generator.NextValue(s.Value, s.Def.Min, s.Def.Max, s.Def.Variance);

            bool changed = s.LastSentValue is null || Math.Abs(s.Value - s.LastSentValue.Value) >= (sc?.Deadband ?? 0);
            bool silentTooLong = s.LastSentAt is null || now - s.LastSentAt >= TimeSpan.FromSeconds(cfg?.MaxSilence ?? 0);
            if (!changed && !silentTooLong)
            {
                continue;
            }
            s.LastSentValue = s.Value;
            s.LastSentAt = now;
            readings.Add(new Reading(s.Def.Channel, generator.WithOutlier(s.Value), generator.GenerateStatus()));
        }
        if (readings.Count == 0)
        {
            return null;
        }

        var massage = new Message
        {
            Ts = now,
            Seq = i,
            Readings = readings,
        };
        i++;
        Measurements += readings.Count;
        return JsonSerializer.Serialize(massage, JsonOptions);
    }

    private void HandleConfig(string payload)
    {
        ConfigMessage? msg;
        try
        {
            msg = JsonSerializer.Deserialize<ConfigMessage>(payload, JsonOptionsRead);
        }
        catch (JsonException ex)
        {
            Console.WriteLine($"{hardwareId}: invalid config: {ex.Message}");
            return;
        }
        // the retained config comes again after every reconnect
        if (msg?.Channels?.Sensors is null || msg.Version == config?.Version)
        {
            return;
        }
        config = msg;
        pendingAck = msg;
        Console.WriteLine($"{hardwareId}: config version {msg.Version} applied");
    }

    private MqttApplicationMessage CreateAck(int version)
    {
        var ack = new { version, accepted = true, error = (string?)null };
        return new MqttApplicationMessageBuilder()
            .WithTopic($"iot/v1/{hardwareId}/config/ack")
            .WithPayload(JsonSerializer.Serialize(ack, JsonOptions))
            .WithQualityOfServiceLevel(MqttQualityOfServiceLevel.AtLeastOnce)
            .Build();
    }

    private static readonly JsonSerializerOptions JsonOptionsRead = new()
    {
        PropertyNameCaseInsensitive = true,
        Converters = { new JsonStringEnumConverter(JsonNamingPolicy.CamelCase) },
    };

    public MqttApplicationMessage? Create_Message(int defaultInterval)
    {
        var payload = Serializer(defaultInterval);
        if (payload is null)
        {
            return null;
        }
        return new MqttApplicationMessageBuilder()
            .WithTopic($"iot/v1/{hardwareId}/telemetry")
            .WithPayload(payload)
            .WithQualityOfServiceLevel(MqttQualityOfServiceLevel.AtLeastOnce)
            .Build();
    }

    public MqttApplicationMessage Offline()
    {
        return new MqttApplicationMessageBuilder()
            .WithTopic($"iot/v1/{hardwareId}/status")
            .WithPayload("offline")
            .WithQualityOfServiceLevel(MqttQualityOfServiceLevel.AtLeastOnce)
            .WithRetainFlag(true)
            .Build();
    }

    public MqttApplicationMessage Online()
    {
        return new MqttApplicationMessageBuilder()
            .WithTopic($"iot/v1/{hardwareId}/status")
            .WithPayload("online")
            .WithQualityOfServiceLevel(MqttQualityOfServiceLevel.AtLeastOnce)
            .WithRetainFlag(true)
            .Build();
    }

    public static MqttClientTlsOptions? CreateTlsOptions()
    {
        string? caPath = Environment.GetEnvironmentVariable("MQTT_TLS_CA");
        if (string.IsNullOrEmpty(caPath))
        {
            return null;
        }
        var certificate = X509CertificateLoader.LoadCertificateFromFile(caPath);

        return new MqttClientTlsOptionsBuilder()
            .UseTls(true)
            .WithCertificateValidationHandler(args =>
            {
                if (args.SslPolicyErrors.HasFlag(SslPolicyErrors.RemoteCertificateNameMismatch))
                {
                    return false;
                }
                using var chain = new X509Chain
                {
                    ChainPolicy =
                    {
                        TrustMode = X509ChainTrustMode.CustomRootTrust,
                        RevocationMode = X509RevocationMode.NoCheck,
                        CustomTrustStore = { certificate },
                    },
                };
                if (args.Certificate is X509Certificate2 serverCertificate)
                {
                    return chain.Build(serverCertificate);
                }
                using var convertedCert = X509CertificateLoader.LoadCertificate(
                    args.Certificate.GetRawCertData()
                );
                return chain.Build(convertedCert);
            })
            .Build();
    }

    private static readonly MqttClientTlsOptions? Tls = CreateTlsOptions();

    public static MqttClientOptionsBuilder ConfigureTransport(
        MqttClientOptionsBuilder b,
        string add
    )
    {
        if (Tls is null)
        {
            return b.WithTcpServer(add, 1883);
        }
        return b.WithTcpServer(add, 8883).WithTlsOptions(Tls);
    }

    public MqttApplicationMessage CreateClaimRequest(string claimToken)
    {
        var sensors = channels.Select(c => new SensorDeclaration(c.Channel, c.Type)).ToList();
        var actuators = new List<ActuatorDeclaration>();
        var message = new ClaimRequestMessage(
            hardwareId,
            claimToken,
            "v.sim.0.1",
            DateTimeOffset.UtcNow,
            sensors,
            actuators
        );

        return new MqttApplicationMessageBuilder()
            .WithTopic("iot/v1/claim/request")
            .WithPayload(JsonSerializer.Serialize(message, JsonOptions))
            .WithQualityOfServiceLevel(MqttQualityOfServiceLevel.AtLeastOnce)
            .Build();
    }

    public async Task Publish_Sim_Message(int delay, string add, CancellationToken ct)
    {
        Stopwatch sw = Stopwatch.StartNew();

        string? groupKey = Environment.GetEnvironmentVariable("Claim__GroupKey");
        if (groupKey is null)
        {
            Console.WriteLine("ClaimGroupKey is null.");
            return;
        }

        DeviceKeyVerifier deviceKeyVerifier = new DeviceKeyVerifier(groupKey);
        var key = deviceKeyVerifier.Calculate(hardwareId);
        var password = Environment.GetEnvironmentVariable("MQTT_PASSWORD");

        var mqttFactory = new MqttClientFactory();

        using var mqttClient = mqttFactory.CreateMqttClient();
        var mqttClientOptions2 = ConfigureTransport(new MqttClientOptionsBuilder(), add)
            .WithClientId(key)
            .Build();

        var ConnAsyncResult = await mqttClient.ConnectAsync(
            mqttClientOptions2,
            CancellationToken.None
        );
        if (ConnAsyncResult.ResultCode != 0)
        {
            Console.WriteLine("Mqtt connection was not succesfull");
            return;
        }
        var taskCompletionSource = new TaskCompletionSource<string>(
            TaskCreationOptions.RunContinuationsAsynchronously
        );
        var configTopic = $"iot/v1/{hardwareId}/config";
        mqttClient.ApplicationMessageReceivedAsync += e =>
        {
            var payload = Encoding.UTF8.GetString(e.ApplicationMessage.Payload.ToArray());
            if (e.ApplicationMessage.Topic == configTopic)
            {
                HandleConfig(payload);
            }
            else if (!taskCompletionSource.TrySetResult(payload))
            {
                Console.WriteLine("Ignoring message");
            }
            return Task.CompletedTask;
        };
        var mqttClientOptions3 = new MqttClientSubscribeOptionsBuilder()
            .WithTopicFilter($"iot/v1/claim/response/{key}", MqttQualityOfServiceLevel.AtLeastOnce)
            .Build();
        var subsribeRequest = await mqttClient.SubscribeAsync(
            mqttClientOptions3,
            CancellationToken.None
        );
        Console.WriteLine($"{subsribeRequest.Items.First().ResultCode.ToString()}");
        var publishResult = await mqttClient.PublishAsync(
            CreateClaimRequest(key),
            CancellationToken.None
        );
        string taskCompleteResult;
        try
        {
            taskCompleteResult = await taskCompletionSource.Task.WaitAsync(
                TimeSpan.FromSeconds(10)
            );
        }
        catch (TimeoutException ex)
        {
            Console.WriteLine($"ERROR:{ex}");
            return;
        }

        await mqttClient.DisconnectAsync();
        var deserializededtaskCompleteResult = JsonSerializer.Deserialize<ClaimResponseMessage>(
            taskCompleteResult,
            JsonOptionsRead
        );
        if (deserializededtaskCompleteResult is null)
        {
            return;
        }
        if (deserializededtaskCompleteResult.Status != ClaimStatus.Credentials)
        {
            Console.WriteLine(
                $"Status is not Credantials, {deserializededtaskCompleteResult.Status}"
            );
            return;
        }

        var mqttClientOptions = ConfigureTransport(new MqttClientOptionsBuilder(), add)
            .WithClientId(hardwareId)
            .WithCredentials(
                deserializededtaskCompleteResult.Username,
                deserializededtaskCompleteResult.Password
            )
            .WithWillTopic($"iot/v1/{hardwareId}/status")
            .WithWillPayload("offline")
            .WithWillQualityOfServiceLevel(MqttQualityOfServiceLevel.AtLeastOnce)
            .WithWillRetain(true)
            .Build();

        var clientConnectResultFromReconect = await mqttClient.ConnectAsync(
            mqttClientOptions,
            CancellationToken.None
        );
        if (clientConnectResultFromReconect.ResultCode != 0)
        {
            Console.WriteLine("Mqtt connection was not succesfull");
            return;
        }
        Connected = true;
        var offline = Offline();

        var online = Online();
        var PublishAsyncResult1 = await mqttClient.PublishAsync(online, CancellationToken.None);
        await mqttClient.SubscribeAsync(
            new MqttClientSubscribeOptionsBuilder()
                .WithTopicFilter(configTopic, MqttQualityOfServiceLevel.AtLeastOnce)
                .Build(),
            CancellationToken.None
        );

        try
        {
            while (!ct.IsCancellationRequested)
            {
                try
                {
                    // ack from the loop, not the receive handler: awaiting a QoS 1 publish there can block receiving its PUBACK
                    if (pendingAck is { } toAck)
                    {
                        pendingAck = null;
                        await mqttClient.PublishAsync(CreateAck(toAck.Version), CancellationToken.None);
                    }
                    var applicationMessage = Create_Message(delay);
                    if (applicationMessage is null)
                    {
                        await Task.Delay(TimeSpan.FromSeconds(1), ct);
                        continue;
                    }

                    Stopwatch sw1 = Stopwatch.StartNew();
                    var PublishAsyncResult = await mqttClient.PublishAsync(
                        applicationMessage,
                        CancellationToken.None
                    );
                    if (!PublishAsyncResult.IsSuccess)
                    {
                        Console.WriteLine(
                            $"Publish failed: {PublishAsyncResult.ReasonCode} {PublishAsyncResult.ReasonString}"
                        );
                        Failed++;
                    }
                    else
                    {
                        Sent++;

                        Times.Add(sw1.Elapsed.TotalMilliseconds);
                    }
                }
                catch (Exception ex) when (ex is not OperationCanceledException)
                {
                    Console.WriteLine($"{ex}");
                    Failed++;
                }
                await Task.Delay(TimeSpan.FromSeconds(1), ct);
            }
        }
        catch (TaskCanceledException)
        {
            Console.WriteLine("Task was cancelled.");
        }
        try
        {
            var PublishAsyncResult2 = await mqttClient.PublishAsync(
                offline,
                CancellationToken.None
            );

            await mqttClient.DisconnectAsync();
        }
        catch (Exception ex)
        {
            Console.WriteLine($"{ex}");
        }
        Console.WriteLine("MQTT application message is published. Disconnected device is offline");
        sw.Stop();
    }
}
