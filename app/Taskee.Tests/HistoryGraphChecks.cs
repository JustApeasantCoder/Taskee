using System.Text;
using System.Text.Json;
using Taskee.Core;

internal static class HistoryGraphChecks
{
    public static void Run(Action<bool,string> check)
    {
        var stat=new StatConfig {Metric="cpu.usage",Label="CPU",Reading="average",WindowSeconds=30};
        var config=new AppConfig {Items=[stat]};
        var engine=new MetricEngine();
        var frame=new SensorFrame {Timestamp=10000,System=new() {["cpu.usage"]=20}};
        engine.Build(config,frame,0,10000);frame.System["cpu.usage"]=80;
        var item=engine.Build(config,frame,10,10000).Columns[0].Items[0];
        check(item.Number==20&&item.History?.Current=="80%","Hover history shows live samples even when the card shows an average");
        check(item.History?.Points[0].X==707&&item.History.Points[^1].X==1000,"History uses compressed elapsed time and leaves uncollected time blank");
        check(item.History?.Top=="100%"&&item.History.Bottom=="0%","Percentage graphs use a stable zero-to-100 scale");
        check(item.History?.Ticks?.SequenceEqual(["100%","75%","50%","25%","0%"])==true,"Percentage grid labels show each quarter of the graph scale");
        check(item.History?.Latest==item.History?.Points[^1],"The latest-reading marker follows the last live sample");
        frame.Timestamp=0;
        var missing=engine.Build(config,frame,20,10000).Columns[0].Items[0];
        check(missing.History?.Current=="—"&&missing.History.Points.Any(p=>p.Y==null),"Stale samples break the history line and clear the live value");
        check(missing.History?.Latest==null,"Unavailable readings do not mark old data as the latest live sample");
        frame.Timestamp=10000;frame.System["cpu.usage"]=35;
        var resumed=engine.Build(config,frame,21,10000).Columns[0].Items[0];
        check(resumed.History?.Points[^1].Y==350&&resumed.History.Points[^2].Y==null,"A resumed sensor appears immediately without bridging its gap");
        config.Paused=true;
        check(engine.Build(config,frame,25,10000).Columns[0].Items[0].History!.Points[^1].Y==null,"Pausing creates a history gap");
        config.Paused=false;frame.System["cpu.usage"]=double.NaN;
        var invalid=engine.Build(config,frame,27,10000).Columns[0].Items[0];
        check(invalid.Number==null&&invalid.History!.Points[^1].Y==null,"Invalid live sensor values remain serializable unavailable samples");
        config.Paused=false;stat.Enabled=false;frame.System["cpu.usage"]=90;engine.Build(config,frame,30,10000);stat.Enabled=true;
        check(engine.Build(config,frame,31,10000).Columns[0].Items[0].History!.Summary.Contains("High 90%"),"History keeps collecting while a card is hidden");
        stat.Reading="sessionPeak";frame.System["cpu.usage"]=40;engine.Build(config,frame,35,10000);engine.ResetPeaks();
        var reset=engine.Build(config,frame,36,10000).Columns[0].Items[0];
        check(reset.Number==40&&reset.History!.Summary.Contains("High 90%"),"Resetting session peaks preserves the hover history");
        stat.Metric="memory.percent";frame.System["memory.percent"]=12;
        check(engine.Build(config,frame,37,10000).Columns[0].Items[0].History!.Points.Count==1,"Changing the metric starts a new history");
        config.Appearance.Tooltips=false;
        check(engine.Build(config,frame,38,10000).Columns[0].Items[0].History==null,"Disabling hover graphs omits their snapshot payload");

        var series=new Series();series.Add(0,1000);series.Add(3301,20);series.Add(3302,99);series.Add(3303,20);
        var graph=HistoryGraph.Create(series,3601,new(20,"%","","","Live"),new() {Metric="cpu.usage"});
        check(graph.Points.Any(p=>p.Y==990)&&!graph.Summary.Contains("1000"),"Downsampling keeps a brief spike and excludes expired readings");
        var hour=new Series();
        foreach(int t in new[] {0,2700,3300,3540,3590,3600}) hour.Add(t,50);
        var hourGraph=HistoryGraph.Create(hour,3600,new(50,"%","","","Live"),new() {Metric="cpu.usage"});
        check(hourGraph.Points.Select(p=>p.X).SequenceEqual([0,169,303,498,707,1000]),"An hour fits the plot with greater magnification for the latest seconds");
        check((hourGraph.Points[5].X-hourGraph.Points[4].X)/10d>(hourGraph.Points[4].X-hourGraph.Points[3].X)/50d,
            "Each recent second has more space than older seconds");
        check(hourGraph.TimeTicks!.SequenceEqual([new(0,"−1h"),new(303,"−5m"),new(581,"−30s"),new(781,"−5s"),new(1000,"Now")]),
            "Time labels carry the same nonlinear coordinates as their readings");
        var seconds=new Series();
        for(int i=0;i<=10;i++) seconds.Add(i*.5,20+i);
        var secondsGraph=HistoryGraph.Create(seconds,5,new(30,"%","","","Live"),new() {Metric="cpu.usage"});
        check(secondsGraph.Points.Count==11&&secondsGraph.Points[0].X==781&&secondsGraph.Points[^1].X==1000,
            "The latest five seconds retain every half-second sample across a readable section of the plot");
        hour.Add(3601,null);hour.Add(3602,75);
        var hourGap=HistoryGraph.Create(hour,3602,new(75,"%","","","Live"),new() {Metric="cpu.usage"});
        check(hourGap.Points.Any(p=>p.Y==null)&&hourGap.Latest?.X==1000&&hourGap.Points.All(p=>p.X>0),
            "Compressed history expires the hour boundary and preserves a recent missing-data gap");
        var dense=new Series();
        for(int i=0;i<=14400;i++) dense.Add(i*.5,i==7300?99:i>=14000&&i<=14010?null:50);
        var denseGraph=HistoryGraph.Create(dense,7200,new(50,"%","","","Live"),new() {Metric="cpu.usage"});
        check(dense.Window(7200,HistoryGraph.WindowSeconds).Count==7201&&denseGraph.Points.Count<=HistoryGraph.MaxPoints,
            "Two hours at the fastest refresh retain only one hour and keep the snapshot bounded");
        check(denseGraph.Points.Any(p=>p.Y==990)&&denseGraph.Points.Any(p=>p.Y==null)&&denseGraph.Latest?.X==1000,
            "Screen-space downsampling preserves an old spike, recent gaps, and the live endpoint");
        check(dense.Read(7200,50,"peak",600)==50&&dense.Read(7200,50,"average",600)==50,
            "Longer graph retention does not extend rolling card aggregation windows");
        var interrupted=new Series();
        interrupted.Add(0,20);interrupted.Add(1,99);interrupted.Add(2,null);
        interrupted.Add(3,10);interrupted.Add(4,null);interrupted.Add(5,50);interrupted.Add(3600,60);
        var interruptedGraph=HistoryGraph.Create(interrupted,3600,new(60,"%","","","Live"),new() {Metric="cpu.usage"});
        check(interruptedGraph.Points.Select(p=>p.Y).SequenceEqual(new int?[] {200,990,null,100,null,500,600}),
            "Compressed buckets preserve extrema on both sides of multiple gaps without joining across missing readings");
        var fragmented=new Series();
        for(int i=0;i<=7200;i++) fragmented.Add(i*.5,i%7==0?null:(i*37)%101);
        var fragmentedGraph=HistoryGraph.Create(fragmented,3600,new(63,"%","","","Live"),new() {Metric="cpu.usage"});
        check(fragmentedGraph.Points.Count<=HistoryGraph.MaxPoints&&fragmentedGraph.Points.Any(p=>p.Y==0)
            &&fragmentedGraph.Points.Any(p=>p.Y==1000)&&fragmentedGraph.Latest?.X==1000,
            "Heavily interrupted hour histories preserve extremes and the live endpoint within the native point limit");
        series.Clear();series.Add(1,1.2);
        graph=HistoryGraph.Create(series,1,new(1.2,"V","Board voltage","Test","Live"),new() {Metric="sensor"});
        check(graph.Current=="1.20 V"&&graph.Title=="Board voltage"&&graph.Points.Single().Y==500,"A single constant sensor sample has valid geometry and units");
        var flat=new Series();flat.Add(1,20);
        var flatGraph=HistoryGraph.Create(flat,1,new(20,"W","","","Live"),new() {Metric="cpu.power"});
        check(flatGraph.Top!=flatGraph.Bottom,"Constant whole-number readings still have distinguishable axis labels");
        check(flatGraph.Ticks?.Distinct().Count()==5&&flatGraph.Current=="20 W","Steady readings have five distinct scale labels without changing the current value");
        flat.Clear();flat.Add(1,0);
        var zeroGraph=HistoryGraph.Create(flat,1,new(0,"W","","","Live"),new() {Metric="cpu.power"});
        check(zeroGraph.Ticks?.Distinct().Count()==5&&zeroGraph.Bottom=="0 W","A zero reading keeps the nonnegative scale and distinct intermediate labels");
        series.Add(2,double.NaN);series.Add(3,double.PositiveInfinity);
        graph=HistoryGraph.Create(series,3,new(null,"V","Board voltage","Test","Unavailable"),new() {Metric="sensor"});
        check(graph.Current=="—"&&graph.Points.Any(p=>p.Y==null),"Non-finite readings become graph gaps");
        series.Clear();series.Add(1,0);series.Add(10,100);
        graph=HistoryGraph.Create(series,10,new(100,"°C","CPU","Test","Live"),new() {Metric="cpu.temp",Unit="f",Precision=0});
        check(graph.Current=="212°F"&&graph.Summary.Contains("Low 32°F"),"Graph values and extrema follow Fahrenheit display units");
        check(graph.Ticks?.SequenceEqual(["250°F","200°F","150°F","100°F","50°F","0°F"])==true,"Temperature ticks are rounded in the selected Fahrenheit units");
        series.Clear();series.Add(1,125000);
        graph=HistoryGraph.Create(series,1,new(125000,"B/s","Ethernet","Windows","Live"),new() {Metric="network.down",Unit="mbps",Precision=1});
        check(graph.Current=="1.0 Mbps"&&graph.Summary.Contains("1.0 Mbps"),"Network graphs use the configured byte-to-bit conversion");
        check(graph.Ticks?.Distinct().Count()==5&&graph.Ticks.All(t=>t.EndsWith(" Mbps")),"Network scale labels remain distinct after conversion and rounding");
        series.Clear();graph=HistoryGraph.Create(series,1,new(null,"W","","","Unavailable"),new() {Metric="cpu.power"});
        check(graph.Points.Count==0&&graph.Summary=="Waiting for readings","An empty history clearly waits for readings");

        var temperature=new StatConfig {Metric="cpu.temp",Precision=0};
        var temperatures=new Series();temperatures.Add(0,45);temperatures.Add(1,72);
        var rounded=HistoryGraph.Create(temperatures,1,new(72,"°C","","","Live"),temperature);
        check(rounded.Ticks!.SequenceEqual(["80°C","70°C","60°C","50°C","40°C"]),"Temperature scales use round, evenly spaced tick values");
        temperatures.Clear();temperatures.Add(0,65);
        var steady=HistoryGraph.Create(temperatures,0,new(65,"°C","","","Live"),temperature);
        temperatures.Add(1,66.5);
        var moved=HistoryGraph.Create(temperatures,1,new(66.5,"°C","","","Live"),temperature);
        check(moved.Ticks!.SequenceEqual(steady.Ticks!),"Small changes retain the current scale instead of shifting the graph");
        temperatures.Add(2,90);
        var expanded=HistoryGraph.Create(temperatures,2,new(90,"°C","","","Live"),temperature);
        check(expanded.Top=="100°C"&&expanded.Latest?.Y==750,"A new peak immediately expands the scale and stays inside the graph");
        temperatures.Add(3603,65);
        var pending=HistoryGraph.Create(temperatures,3603,new(65,"°C","","","Live"),temperature);
        temperatures.Add(3632,65);
        var held=HistoryGraph.Create(temperatures,3632,new(65,"°C","","","Live"),temperature);
        temperatures.Add(3633,65);
        var shrunk=HistoryGraph.Create(temperatures,3633,new(65,"°C","","","Live"),temperature);
        check(pending.Ticks!.SequenceEqual(expanded.Ticks!)&&held.Ticks!.SequenceEqual(expanded.Ticks!)&&!shrunk.Ticks!.SequenceEqual(expanded.Ticks!),"An expired peak shrinks the scale only after 30 seconds of a smaller range");
        temperature.Unit="f";
        var changedUnits=HistoryGraph.Create(temperatures,3634,new(65,"°C","","","Live"),temperature);
        check(changedUnits.Current=="149°F"&&changedUnits.Ticks!.All(t=>t.EndsWith("°F")),"Changing display units refreshes the retained scale immediately");

        var alertStat=new StatConfig {Metric="cpu.usage",Alerts=true,Warning=80,Critical=95};
        var alertConfig=new AppConfig {Items=[alertStat],Appearance=new() {WarningColor="#FDBA74",CriticalColor="#FDA4AF"}};
        frame.System["cpu.usage"]=61;
        var alerted=new MetricEngine().Build(alertConfig,frame,0,10000).Columns[0].Items[0].History!;
        check(alerted.Thresholds!.SequenceEqual([new(800,"#FDBA74","Warning 80%"),new(950,"#FDA4AF","Critical 95%")]),"Alert lines use underlying threshold values and the configured warning and critical colors");
        temperature.Alerts=true;temperature.Warning=80;temperature.Critical=95;
        var temperatureAlert=HistoryGraph.Create(temperatures,3635,new(65,"°C","","","Live"),temperature);
        check(temperatureAlert.Thresholds!.Count==2&&temperatureAlert.Thresholds[0].Label=="Warning 176°F"&&temperatureAlert.Thresholds[1].Label=="Critical 203°F"
            &&temperatureAlert.Thresholds[0].Y<temperatureAlert.Thresholds[1].Y,"Temperature threshold labels convert to Fahrenheit and both thresholds fit the scale");
        temperature.Critical=temperature.Warning;
        check(HistoryGraph.Create(temperatures,3636,new(65,"°C","","","Live"),temperature).Thresholds!.Single().Label=="Critical 176°F","Coincident alert thresholds draw one critical line");
        temperature.Alerts=false;
        check(HistoryGraph.Create(temperatures,3637,new(65,"°C","","","Live"),temperature).Thresholds!.Count==0,"Disabling alerts removes all threshold lines");

        var networkHistory=new Series();networkHistory.Add(0,2_000_000);networkHistory.Add(1,300_000);
        var networkStat=new StatConfig {Metric="network.down"};
        var networkPeak=HistoryGraph.Create(networkHistory,1,new(300_000,"B/s","","","Live"),networkStat);
        networkHistory.Add(3602,300_000);
        var networkPending=HistoryGraph.Create(networkHistory,3602,new(300_000,"B/s","","","Live"),networkStat);
        networkHistory.Add(3631,300_000);
        var networkHeld=HistoryGraph.Create(networkHistory,3631,new(300_000,"B/s","","","Live"),networkStat);
        networkHistory.Add(3632,300_000);
        var networkShrunk=HistoryGraph.Create(networkHistory,3632,new(300_000,"B/s","","","Live"),networkStat);
        check(networkPending.Ticks!.SequenceEqual(networkPeak.Ticks!)&&networkHeld.Ticks!.SequenceEqual(networkPeak.Ticks!)&&!networkShrunk.Ticks!.SequenceEqual(networkPeak.Ticks!),"Automatic network unit changes preserve the full 30-second scale shrink delay");

        var full=new AppConfig {Items=new(Enumerable.Range(0,32).Select(i=>new StatConfig {Metric="cpu.usage",Label="CPU "+i,Alerts=true}))};
        var fullEngine=new MetricEngine();PanelSnapshot panel=new();
        for(int i=0;i<=720;i++) {frame.System["cpu.usage"]=20+i%79;panel=fullEngine.Build(full,frame,i*5,10000);}
        var items=panel.Columns.SelectMany(c=>c.Items).ToList();
        check(items.All(i=>i.History!.Points.Count<=HistoryGraph.MaxPoints&&i.History.Points.All(p=>p.X is >=0 and <=1000&&p.Y is >=0 and <=1000)),"A long session keeps all 32 graphs bounded with valid coordinates");
        var wire=new JsonSerializerOptions {PropertyNamingPolicy=JsonNamingPolicy.CamelCase};
        string json=JsonSerializer.Serialize(panel,wire);
        check(Encoding.UTF8.GetByteCount(json)<262144,"All 32 history graphs, latest markers, and alert lines fit the native snapshot size limit");
        var roundtrip=JsonSerializer.Deserialize<PanelSnapshot>(json,wire)!;
        check(roundtrip.Columns[0].Items[0].History!.Points.SequenceEqual(items[0].History!.Points),"History coordinates survive the app-to-native JSON snapshot");
        check(roundtrip.Columns[0].Items[0].History!.Ticks!.SequenceEqual(items[0].History!.Ticks!),"Formatted scale labels survive the app-to-native JSON snapshot");
        check(roundtrip.Columns[0].Items[0].History!.TimeTicks!.SequenceEqual(items[0].History!.TimeTicks!),"Compressed time labels survive the app-to-native JSON snapshot");
        string alertJson=JsonSerializer.Serialize(alerted,wire);
        var alertRoundtrip=JsonSerializer.Deserialize<HistoryGraph>(alertJson,wire)!;
        check(alertRoundtrip.Latest==alerted.Latest&&alertRoundtrip.Thresholds!.SequenceEqual(alerted.Thresholds!),"Latest marker and alert lines survive the app-to-native JSON snapshot");
    }
}
