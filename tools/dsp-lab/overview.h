#pragma once
#include "analysis.h"

namespace lab {
inline String escaped(const var& v) {
    return v.toString().replace("&","&amp;").replace("<","&lt;").replace(">","&gt;");
}

inline void overview(File dir, const var& entries, int failed) {
    auto html = output(dir,"index.html");
    html << R"html(<!doctype html><meta charset="utf-8"><title>MR DSP Lab</title>
<style>
body{background:#101820;color:#dce8f2;font:15px system-ui;margin:4%}
table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums}
th,td{text-align:right;padding:12px;border-bottom:1px solid #324150}
th{background:#192837;position:sticky;top:0}td:first-child,th:first-child{text-align:left}
a{color:#55dfcf}em{color:#ffb05a}small{color:#abbeca}tr:hover{background:#192837}
</style><h1>MR DSP Lab</h1><p>)html"
         << entries.size() << " runs &middot; " << failed
         << " failed &middot; <a href='summary.json'>JSON</a></p>"
         << "<p>Maximum absolute difference, 20 Hz to 20 kHz above &minus;90 dB. "
            "Time per render in ms, native / reference.</p>"
            "<table><tr><th>Case / reference</th><th>Hz</th><th>Block</th><th>Signal</th>"
            "<th>&Delta; dB</th><th>&Delta; &deg;</th><th>Time, ms</th><th>Plots</th></tr>\n";
    for (const auto& entry : *entries.getArray()) {
        auto key = entry["directory"].toString();
        const auto& job = entry["conditions"];
        const auto& result = entry["result"];
        auto metric = [](const var& v) { return v.isVoid()?String("-"):String(double(v),5); };
        html << "<tr><td>" << key << " &nbsp; " << escaped(job["name"])
             << "<br><small>" << escaped(result["reference"]["name"]) << "</small>"
             << "</td><td>" << escaped(job["rate"]) << "</td><td>" << escaped(job["block"])
             << "</td><td>" << escaped(job["signal"]) << "</td>";
        if (entry.hasProperty("error")) {
            html << "<td colspan='4'><em>" << escaped(entry["error"]) << "</em></td></tr>\n";
            continue;
        }
        html << "<td>" << metric(result["maxAbsDb"]) << "</td><td>" << metric(result["maxAbsDegrees"])
             << "</td><td>" << metric(result["native"]["processMs"]) << " / "
             << metric(result["reference"]["processMs"]) << "</td><td>";
        if (result["reference"].hasProperty("warning"))
            html << "<em>" << escaped(result["reference"]["warning"]) << "</em><br>";
        if (result.hasProperty("nativeEq"))
            html << "<a href='" << key << "/magnitude.svg'>dB</a> &nbsp; "
                 << "<a href='" << key << "/phase.svg'>Phase</a> &nbsp; ";
        html << "<a href='" << key << "/waveform.svg'>Wave</a> &nbsp; "
             << "<a href='" << key << "/result.json'>Data</a></td></tr>\n";
    }
    html << "</table>";
    html.close();
}
}
