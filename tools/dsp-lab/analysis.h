#pragma once
#include "render.h"
#include <fstream>
#include <iomanip>
#include <bit>

namespace lab {
using Curve = std::vector<double>;
struct Measurement {
    File dir;
    const Run& run;
    const Samples& native;
    const Samples& reference;
    var& report;
};
inline std::ofstream output(File dir, String name) {
    std::ofstream file(std::filesystem::path(dir.getChildFile(name).getFullPathName().toWideCharPointer()));
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file << std::setprecision(12);
    return file;
}

// Draw the two series in the same coordinate system, including narrow peaks.
template<class Series>
void plot(File dir, String name, const Series& a, const Series& b, int first, int end,
          double dx, bool logX, String units) {
    auto svg = output(dir, name + ".svg");
    auto bounds = [&](const Series& y) { return std::minmax_element(y.begin()+first, y.begin()+end); };
    auto [al, ah] = bounds(a);
    auto [bl, bh] = bounds(b);
    double lo = std::min(*al, *bl), hi = std::max(*ah, *bh);
    double margin = std::max((hi-lo)*.08, .0001);
    lo -= margin;
    hi += margin;
    auto x = [&](double i) {
        return 95 + 850 * (logX ? std::log(i/first)/std::log((end-1.)/first) : (i-first)/(end-1-first));
    };
    auto y = [&](double v) { return 330 - (v-lo)*260/(hi-lo); };
    svg << R"(<svg xmlns="http://www.w3.org/2000/svg" width="1000" height="400" style="background:#101820;font:14px sans-serif" fill="#dce8f2">
<text x="95" y="32">MR DSP Lab  /  )" << name << "   " << units
        << R"(</text><text x="660" y="32" fill="#55dfcf">Native</text><text x="805" y="32" fill="#ffb05a">Reference - -</text>)";
    svg << std::setprecision(5);
    for (int j=0; j<=5; ++j) {
        double v = lo + j*(hi-lo)/5;
        double i = logX ? first*std::pow((end-1.)/first, j/5.) : first+j*(end-1.-first)/5;
        svg << "<path stroke='#324150' d='M95 " << y(v) << " H945 M" << x(i) << " 70 V330'/>"
            << "<text x='8' y='" << y(v)+4 << "'>" << v << "</text>"
            << "<text text-anchor='middle' x='" << x(i) << "' y='355'>" << i*dx << "</text>";
    }
    svg << "<text x='500' y='385'>" << (logX ? "Hz" : "samples") << "</text>";
    for (auto series : {&a, &b}) {
        svg << "<polyline fill='none' stroke-width='2' stroke='"
            << (series == &a ? "#55dfcf'" : "#ffb05a' stroke-dasharray='6 4'") << " points='";
        for (int i=first; i<end; ++i) svg << x(i) << "," << y((*series)[i]) << " ";
        svg << "'/>";
    }
    svg << "</svg>";
    svg.close();
}

inline void waveform(const Measurement& m) {
    auto csv = output(m.dir, "waveform.csv");
    csv << "sample,input,native,reference,delta\n";
    double sum=0, peak=0;
    for (int i=0; i<m.run.n; ++i) {
        double d = double(m.native[i])-m.reference[i];
        sum += d*d;
        peak = std::max(peak, std::abs(d));
        csv << i << ',' << m.run.input[i] << ',' << m.native[i] << ',' << m.reference[i] << ',' << d << '\n';
    }
    csv.close();
    put(m.report, "rmsError", std::sqrt(sum/m.run.n));
    put(m.report, "maxError", peak);
    plot(m.dir, "waveform", m.native, m.reference, 0,
         m.run.signal=="impulse" ? std::min(m.run.n, 512) : m.run.n, 1, false, "amplitude");
}

struct Spectrum {
    Curve db, phase;
    Spectrum(const Samples& ir, double level) {
        int n = static_cast<int>(ir.size());
        juce::dsp::FFT fft(std::countr_zero(static_cast<unsigned>(n)));
        Samples buf(2*n);
        std::copy(ir.begin(), ir.end(), buf.begin());
        fft.performRealOnlyForwardTransform(buf.data(), true);
        for (int i=0; i<=n/2; ++i) {
            std::complex<double> h(buf[2*i], buf[2*i+1]);
            db.push_back(20*std::log10(std::max(1.e-7, std::abs(h)/level)));
            phase.push_back(std::arg(h)*180/pi);
        }
    }

    // Single-band descriptors. Locate interpolated half-gain or -3 dB crossings.
    var features(double df, int rate) const {
        auto result = object();
        int last = static_cast<int>(db.size())-1;
        auto at = [&](double hz) {
            double pos = std::clamp(hz/df, 0., double(last));
            int i = std::min(static_cast<int>(pos), last-1);
            return std::lerp(db[i], db[i+1], pos-i);
        };
        auto crossing = [&](int start, int step, double target) {
            for (int i=start; i+step>=0 && i+step<=last; i+=step) {
                double d = db[i+step]-db[i];
                if (d != 0 && (db[i]-target)*(db[i+step]-target)<=0)
                    return df*(i+step*(target-db[i])/d);
            }
            return -1.;
        };
        bool low = db.front() > db.back();
        if (std::abs(db.front()-db.back()) > 30) {
            double pass = low ? db.front() : db.back();
            double fc = crossing(low?0:last, low?1:-1, pass-10*std::log10(2.));
            put(result, "shape", low?"lowpass":"highpass");
            put(result, "gainDb", pass);
            if (fc>0) {
                put(result, "cutoffHz", fc);
                double outer = low?4*fc:fc/4, inner = low?2*fc:fc/2;
                if (outer>=df && outer<rate*.5)
                    put(result, "slopeDbPerOctaveOutward", at(outer)-at(inner));
            }
            return result;
        }
        double base = (db.front()+db.back())/2;
        auto extreme = std::max_element(db.begin(), db.end(), [base](double x,double y){
            return std::abs(x-base) < std::abs(y-base);
        });
        int i = static_cast<int>(extreme-db.begin());
        put(result, "gainDb", *extreme);
        if (std::abs(*extreme-base)<.01 || i==0 || i==last) {
            put(result, "shape", "flat");
            return result;
        }
        put(result, "shape", "peak");
        double target = (*extreme+base)/2;
        double l = crossing(i,-1,target), h = crossing(i,1,target);
        put(result, "centerHz", i*df);
        if (l>0 && h>l) {
            double u = std::tan(pi*l/rate), v = std::tan(pi*h/rate);
            put(result, "q", std::sqrt(u*v)/(v-u));
            put(result, "bandwidthHz", h-l);
        }
        return result;
    }
};

inline void eq(const Measurement& m) {
    if (m.run.signal != "impulse") return;
    Spectrum a(m.native, m.run.level), b(m.reference, m.run.level);
    double df = double(m.run.rate)/m.run.n;
    int end = m.run.n/2;
    put(m.report, "binHz", df);
    put(m.report, "nativeEq", a.features(df, m.run.rate));
    put(m.report, "referenceEq", b.features(df, m.run.rate));
    auto csv = output(m.dir, "eq.csv");
    csv << "hz,nativeDb,referenceDb,deltaDb,nativeDegrees,referenceDegrees,deltaDegrees\n";
    double maxDb=0, maxPhase=0;
    int count=0;
    for (int i=0; i<=end; ++i) {
        double d = a.db[i]-b.db[i], p = std::remainder(a.phase[i]-b.phase[i],360.);
        csv << i*df << ',' << a.db[i] << ',' << b.db[i] << ',' << d << ','
            << a.phase[i] << ',' << b.phase[i] << ',' << p << '\n';
        if (i*df>=20 && i*df<=20000 && std::min(a.db[i],b.db[i])>-90) {
            ++count;
            maxDb = std::max(maxDb,std::abs(d));
            maxPhase = std::max(maxPhase,std::abs(p));
        }
    }
    csv.close();
    put(m.report, "comparedBins", count);
    if (count) {
        put(m.report, "maxAbsDb", maxDb);
        put(m.report, "maxAbsDegrees", maxPhase);
    }
    int first = std::max(1, static_cast<int>(20/df));
    plot(m.dir, "magnitude", a.db,b.db,first,end,df,true,"dB");
    plot(m.dir, "phase", a.phase,b.phase,first,end,df,true,"degrees");
}
inline void analyse(const Measurement& m) {
    using Module = void(*)(const Measurement&);
    for (Module module : {waveform, eq}) module(m);
}
}
