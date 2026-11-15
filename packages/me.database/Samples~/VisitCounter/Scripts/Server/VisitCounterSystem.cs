using MultiEngine;

namespace Samples.VisitCounter;

// Visit Counter - the sample of package me.database.
//
// A record is a plain C# class: [Persistent] names its table, [Key] its key, [Indexed] makes a
// member fast to search. Db.Save never blocks a tick (the write happens in the background);
// loads and queries are awaited, and the code after await comes back to the server's thread.
//
// Press Play (with a client or two), stop, press Play again: the counts go on from where they were,
// because they are in the database (Saved/Database/editor.db). Window > Database shows the table.
[Persistent("sample_visits")]
public sealed class VisitRecord
{
    [Key] public string Player = "";
    public int Visits;
    [Indexed] public DateTime LastVisit;
}

public sealed class VisitCounterSystem : ServerSystem
{
    public override async void OnPlayerConnected(Player player)
    {
        // the account the server verified (package me.auth; in play mode a dev account per client) is
        // the key of everything saved about a player; without me.auth the slot number stands in for it
        string key = player.Account?.AccountId ?? "player" + player.Id;
        var record = await Db.LoadOrCreateAsync<VisitRecord>(key);
        record.Visits++;
        record.LastVisit = DateTime.UtcNow;
        Db.Save(record);

        var top = await Db.Query<VisitRecord>().OrderByDescending(r => r.Visits).Take(3).ToListAsync();
        Log.Info($"[database sample] {key}: visit {record.Visits}. Most visits: {string.Join(", ", top.Select(r => $"{r.Player}={r.Visits}"))}");

        int total = await Db.GetAsync("sample.totalVisits", 0);
        Db.Set("sample.totalVisits", total + 1);  // a single value, no record class needed
    }
}
