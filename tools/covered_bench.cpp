// Covered-device bench: runs CoveredImu (src/runtime/covered_imu.hpp) over recorded holds and scores it against the
// optical truth recorded alongside. holds.txt comes from lhtool replays with LH_DUMP and --cover (see the docs in
// docs/covered-imu.md). Each argument is one configuration, "key=value,key=value" (empty: defaults).
//   g++ -O2 -std=c++17 -I src -I <eigen3> tools/covered_bench.cpp -o covered_bench && ./covered_bench holds.txt "" "position=0"
#include "runtime/covered_imu.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using lh::runtime::CoveredImu;
using lh::runtime::CoveredImuParams;

struct Sample {
  double t;
  Eigen::Vector3d a, g, tp;
  Eigen::Quaterniond tq;
  unsigned sat;
};
struct Hold {
  std::string win, serial;
  CoveredImu::Start start;
  std::vector<Sample> s;
};

static std::vector<Hold> Load(const char* path) {
  std::vector<Hold> holds;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("HOLD", 0) == 0) {
      Hold h;
      std::istringstream hs(line);
      std::string tag;
      hs >> tag >> h.win >> h.serial;
      std::getline(in, line);  // H
      std::istringstream H(line);
      std::string ser, k;
      double t, px, py, pz, qw, qx, qy, qz;
      H >> tag >> ser >> t >> k >> px >> py >> pz >> k >> qw >> qx >> qy >> qz >> k;
      for (int i = 16; i <= 30; ++i) H >> h.start.x[i];
      int acal = 0;
      H >> k >> acal;
      h.start.accCal = acal != 0;
      for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) H >> h.start.accD(r, c);
      double bt, vx = 0, vy = 0, vz = 0;
      if (H >> k >> bt >> k >> vx >> vy >> vz) h.start.velocity = Eigen::Vector3d(vx, vy, vz);
      h.start.worldFromImu.translation() = Eigen::Vector3d(px, py, pz);
      h.start.worldFromImu.linear() = Eigen::Quaterniond(qw, qx, qy, qz).normalized().toRotationMatrix();
      std::getline(in, line);  // U
      std::istringstream U(line);
      double ux, uy, uz;
      U >> tag >> ser >> ux >> uy >> uz;
      h.start.up = Eigen::Vector3d(ux, uy, uz);
      while (std::getline(in, line) && line != "END") {
        Sample s;
        double v[18];
        if (std::sscanf(line.c_str(), "S %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
                        &v[6], &v[7], &v[8], &v[9], &v[10], &v[11], &v[12], &v[13], &v[14]) != 15)
          continue;
        s.t = v[0];
        s.a = {v[1], v[2], v[3]};
        s.g = {v[4], v[5], v[6]};
        s.sat = unsigned(v[7]);
        s.tp = {v[8], v[9], v[10]};
        s.tq = Eigen::Quaterniond(v[11], v[12], v[13], v[14]).normalized();
        h.s.push_back(s);
      }
      if (h.s.size() > 100) holds.push_back(std::move(h));
    }
  }
  return holds;
}

static CoveredImuParams Parse(const std::string& cfg) {
  CoveredImuParams p;
  std::map<std::string, double*> d = {{"zvTau", &p.zvTau}, {"zvGyro", &p.zvGyro}, {"zvAcc", &p.zvAcc}, {"tiltTau", &p.tiltTau},
                                      {"tiltGate", &p.tiltGate}, {"biasTau", &p.biasTau}, {"segAerr", &p.segAerr}, {"segK", &p.segK},
                                      {"segMin", &p.segMin}, {"fadeAfter", &p.fadeAfter}, {"fadeTau", &p.fadeTau}, {"maxOffset", &p.maxOffset}, {"leakV", &p.leakV}, {"leakP", &p.leakP}, {"segMaxT", &p.segMaxT}, {"overrunTau", &p.overrunTau}, {"wbTau", &p.wbTau}, {"wbGyro", &p.wbGyro}, {"wbAcc", &p.wbAcc}, {"wbMax", &p.wbMax}, {"center", &p.center}, {"zvMag", &p.zvMag}, {"zvRes", &p.zvRes}, {"zvQuiet", &p.zvQuiet}, {"zvSoft", &p.zvSoft}, {"zvHold", &p.zvHold}, {"biasZvTau", &p.biasZvTau}, {"biasZvGyro", &p.biasZvGyro}};
  std::map<std::string, bool*> b = {{"position", &p.position}, {"accCal", &p.accCal}, {"segAnchor", &p.segAnchor}, {"levelStill", &p.levelStill}, {"startVel", &p.startVel}, {"biasStill", &p.biasStill}, {"tiltAtZv", &p.tiltAtZv}};
  std::stringstream ss(cfg);
  std::string kv;
  while (std::getline(ss, kv, ',')) {
    const auto eq = kv.find('=');
    if (eq == std::string::npos) continue;
    const std::string k = kv.substr(0, eq);
    const double v = std::atof(kv.c_str() + eq + 1);
    if (d.count(k)) *d[k] = v;
    else if (b.count(k)) *b[k] = v != 0;
    else std::fprintf(stderr, "unknown key %s\n", k.c_str());
  }
  return p;
}

int main(int argc, char** argv) {
  if (argc < 2) { std::fprintf(stderr, "usage: covered_bench holds.txt [config ...]\n"); return 2; }
  const auto holds = Load(argv[1]);
  double moved = 0;
  for (const auto& h : holds) {
    double m = 0;
    for (const auto& s : h.s) m = std::max(m, (s.tp - h.s.front().tp).norm());
    moved += m;
  }
  double startErr = 0, startRot = 0;
  for (const auto& h : holds) {
    startErr += (h.start.worldFromImu.translation() - h.s.front().tp).norm();
    startRot += Eigen::AngleAxisd(Eigen::Quaterniond(h.start.worldFromImu.rotation()) * h.s.front().tq.conjugate()).angle();
  }
  std::printf("%zu holds, truth moved %.2f cm on average; error already at the hold's start %.2f cm %.3f deg\n", holds.size(), 100 * moved / holds.size(),
              100 * startErr / holds.size(), 57.29577951308232 * startRot / holds.size());
  std::vector<std::string> cfgs;
  for (int i = 2; i < argc; ++i) cfgs.push_back(argv[i]);
  if (cfgs.empty()) cfgs.push_back("");
  if (std::getenv("SHORT")) {
    // from the truth's position and velocity (+-50 ms difference), integrate W seconds with the truth's
    // orientation; displacement error at the end against how far the truth went
    for (double W : {0.25, 0.5, 1.0}) {
      double errS = 0, disS = 0, errZ = 0; int n = 0;
      for (const auto& h : holds) {
        if (const char* only = std::getenv("SERIAL"); only && h.serial != only) continue;
        const auto& x = h.start.x;
        const Eigen::Vector3d aa(x[28], x[29], x[30]);
        const Eigen::Matrix3d imuRot = aa.norm() > 1e-12 ? Eigen::AngleAxisd(aa.norm(), aa.normalized()).toRotationMatrix() : Eigen::Matrix3d::Identity();
        for (size_t i0 = 20; i0 + 300 < h.s.size(); i0 += 25) {
          const double t0 = h.s[i0].t;
          const Eigen::Vector3d v0 = (h.s[i0 + 12].tp - h.s[i0 - 12].tp) / (h.s[i0 + 12].t - h.s[i0 - 12].t);
          size_t i1 = i0; while (i1 + 1 < h.s.size() && h.s[i1].t - t0 < W) ++i1;
          const double dis = (h.s[i1].tp - h.s[i0].tp).norm();
          if (dis < 0.03) continue;  // moving windows only
          Eigen::Vector3d p = h.s[i0].tp, v = v0;
          for (size_t i = i0 + 1; i <= i1; ++i) {
            const auto& s = h.s[i]; const double dt = s.t - h.s[i - 1].t;
            if (dt <= 0 || dt > 0.05) continue;
            const Eigen::Vector3d f = imuRot.transpose() * Eigen::Vector3d((s.a[0] - x[22]) * x[25], (s.a[1] - x[23]) * x[26], (s.a[2] - x[24]) * x[27]);
            const Eigen::Vector3d acc = s.tq.toRotationMatrix() * f - x[18] * h.start.up;
            p += v * dt + 0.5 * acc * dt * dt; v += acc * dt;
          }
          errS += (p - h.s[i1].tp).norm(); errZ += (h.s[i0].tp + v0 * (h.s[i1].t - t0) - h.s[i1].tp).norm(); disS += dis; ++n;
        }
      }
      std::printf("W %.2f s: %d moving windows, truth moved %.1f cm, INS end error %.2f cm, constant-velocity error %.2f cm\n", W, n, 100 * disS / n, 100 * errS / n, 100 * errZ / n);
    }
    return 0;
  }
  if (std::getenv("LAG")) {
    // truth acceleration (second difference over +-25 ms) against R f - g up (truth R), at IMU-sample lags
    for (int lag = -30; lag <= 30; lag += 3) {
      double num = 0, den1 = 0, den2 = 0;
      for (const auto& h : holds) {
        const auto& x = h.start.x;
        const Eigen::Vector3d aa(x[28], x[29], x[30]);
        const Eigen::Matrix3d imuRot = aa.norm() > 1e-12 ? Eigen::AngleAxisd(aa.norm(), aa.normalized()).toRotationMatrix() : Eigen::Matrix3d::Identity();
        for (size_t i = 40; i + 40 < h.s.size(); i += 2) {
          const size_t k = 6;
          const double dt = (h.s[i + k].t - h.s[i - k].t) / 2;
          if (dt <= 0 || dt > 0.05) continue;
          const Eigen::Vector3d at = (h.s[i + k].tp - 2 * h.s[i].tp + h.s[i - k].tp) / (dt * dt);
          const size_t j = size_t(int(i) + lag);
          const auto& s = h.s[j];
          const Eigen::Vector3d f = imuRot.transpose() * Eigen::Vector3d((s.a[0] - x[22]) * x[25], (s.a[1] - x[23]) * x[26], (s.a[2] - x[24]) * x[27]);
          const Eigen::Vector3d ai = h.s[i].tq.toRotationMatrix() * f - x[18] * h.start.up;
          num += at.dot(ai); den1 += at.squaredNorm(); den2 += ai.squaredNorm();
        }
      }
      std::printf("lag %+3d samples: corr %.3f  (truth rms %.3f imu rms %.3f)\n", lag, num / std::sqrt(den1 * den2), std::sqrt(den1), std::sqrt(den2));
    }
    return 0;
  }
  if (const char* oz = std::getenv("ORACLE")) {
    // best case: truth orientation, zero velocity whenever the truth is still (speed < ORACLE m/s), linear drift
    // taken out of each segment at its end
    const double still = std::atof(oz);
    double movSum = 0, frzSum = 0; int movN = 0;
    for (const auto& h : holds) {
      const auto& x = h.start.x;
      const Eigen::Vector3d aa(x[28], x[29], x[30]);
      const Eigen::Matrix3d imuRot = aa.norm() > 1e-12 ? Eigen::AngleAxisd(aa.norm(), aa.normalized()).toRotationMatrix() : Eigen::Matrix3d::Identity();
      Eigen::Vector3d p = h.start.worldFromImu.translation(), v = Eigen::Vector3d::Zero(), segStart = p;
      double moving = 0, sum = 0, fsum = 0, hm = 0;
      for (size_t i = 1; i < h.s.size(); ++i) {
        const auto& s = h.s[i];
        const double dt = s.t - h.s[i - 1].t;
        const size_t a0 = i >= 5 ? i - 5 : 0, a1 = std::min(h.s.size() - 1, i + 5);
        const double spd = (h.s[a1].tp - h.s[a0].tp).norm() / std::max(1e-3, h.s[a1].t - h.s[a0].t);
        if (dt > 0 && dt < 0.05) {
          if (spd < still) {
            if (moving > 0) { p -= 0.5 * v * moving; moving = 0; }
            v.setZero();
          } else {
            const Eigen::Vector3d f = imuRot.transpose() * Eigen::Vector3d((s.a[0] - x[22]) * x[25], (s.a[1] - x[23]) * x[26], (s.a[2] - x[24]) * x[27]);
            const Eigen::Vector3d acc = s.tq.toRotationMatrix() * f - x[18] * h.start.up;
            p += v * dt + 0.5 * acc * dt * dt; v += acc * dt; moving += dt;
          }
        }
        sum += (p - s.tp).norm(); fsum += (h.start.worldFromImu.translation() - s.tp).norm();
        hm = std::max(hm, (s.tp - h.s.front().tp).norm());
      }
      if (hm > 0.05) { movSum += sum / h.s.size(); frzSum += fsum / h.s.size(); ++movN; }
    }
    std::printf("oracle (still < %.3f m/s): moving holds %d: oracle INS %.2f cm, frozen %.2f cm\n", still, movN, 100 * movSum / movN, 100 * frzSum / movN);
    return 0;
  }
  if (std::getenv("DIAG")) {
    // with the truth's orientation, where the truth is still: what's left of R f - g up is the accelerometer model's error
    for (const auto& h : holds) {
      const auto& x = h.start.x;
      const Eigen::Vector3d aa(x[28], x[29], x[30]);
      const Eigen::Matrix3d imuRot = aa.norm() > 1e-12 ? Eigen::AngleAxisd(aa.norm(), aa.normalized()).toRotationMatrix() : Eigen::Matrix3d::Identity();
      Eigen::Vector3d sumY = Eigen::Vector3d::Zero(), sumU = Eigen::Vector3d::Zero(), sumC = Eigen::Vector3d::Zero();
      int n = 0;
      for (size_t i = 10; i + 10 < h.s.size(); ++i) {
        if ((h.s[i + 10].tp - h.s[i - 10].tp).norm() > 0.002) continue;
        const auto& s = h.s[i];
        const Eigen::Vector3d f0 = imuRot.transpose() * Eigen::Vector3d((s.a[0] - x[22]) * x[25], (s.a[1] - x[23]) * x[26], (s.a[2] - x[24]) * x[27]);
        const Eigen::Vector3d fc = f0 + h.start.accD * Eigen::Vector4d(f0.x(), f0.y(), f0.z(), 1.0);
        const Eigen::Matrix3d R = s.tq.toRotationMatrix();
        sumY += R * f0 - x[18] * Eigen::Vector3d::UnitY();
        sumU += R * f0 - x[18] * h.start.up;
        sumC += R * fc - x[18] * Eigen::Vector3d::UnitY();
        ++n;
      }
      if (n > 100) std::printf("  %s %s still %d: resid vs Y %.3f, vs device up %.3f, cal(%d) %.3f m/s^2\n", h.win.c_str(), h.serial.c_str(), n,
                               (sumY / n).norm(), (sumU / n).norm(), int(h.start.accCal), (sumC / n).norm());
    }
    return 0;
  }
  for (const auto& cfg : cfgs) {
    const CoveredImuParams p = Parse(cfg);
    double tiltSum = 0; size_t tiltN = 0; for (const auto& hh : holds) tiltN += hh.s.size();
    double sumMean = 0, sumRot = 0, at5 = 0, at10 = 0, atEnd = 0;
    int n5 = 0, n10 = 0;
    std::vector<double> means;
    double movSum = 0, staSum = 0; int movN = 0, staN = 0;
    std::vector<std::vector<Eigen::Vector3d>> traj;
    for (const auto& h : holds) {
      CoveredImu e(p);
      e.Begin(h.start);
      // the start pose and the truth at the start differ by the 2 s of coasting before the hold; both count
      const double t0 = h.s.front().t;
      double sum = 0, rot = 0;
      bool got5 = false, got10 = false;
      traj.emplace_back();
      for (const auto& s : h.s) {
        e.Step(s.t, s.a, s.g, s.sat);
        traj.back().push_back(e.Pose().translation());
        if (const char* tw = std::getenv("TRACE"); tw && h.win + ":" + h.serial == tw) {
          static double next = 0;
          if (s.t - t0 >= next) {
            next = s.t - t0 + 0.25;
            const Eigen::Vector3d o = h.start.worldFromImu.translation(), ep = e.Pose().translation() - o, tp = s.tp - o;
            std::printf("    +%5.2f eng (%6.1f %6.1f %6.1f) truth (%6.1f %6.1f %6.1f) still %d zv %d mov %.2f ge %.2f ae %.2f rot %.1f\n", s.t - t0, ep.x() * 100,
                        ep.y() * 100, ep.z() * 100, tp.x() * 100, tp.y() * 100, tp.z() * 100, e.Still(), e.Zv(), e.Moving(), e.GyroE(), e.AccE(), 57.3 * Eigen::AngleAxisd(Eigen::Quaterniond(e.Pose().rotation()) * s.tq.conjugate()).angle());
          }
        }
        const double err = (e.Pose().translation() - s.tp).norm();
        sum += err;
        rot += Eigen::AngleAxisd(Eigen::Quaterniond(e.Pose().rotation()) * s.tq.conjugate()).angle();
        { const Eigen::Vector3d ue = e.Pose().linear().transpose() * Eigen::Vector3d::UnitY(), ut = s.tq.toRotationMatrix().transpose() * Eigen::Vector3d::UnitY();
          tiltSum += std::acos(std::min(1.0, ue.dot(ut))); }
        if (!got5 && s.t - t0 >= 5) { at5 += err; ++n5; got5 = true; }
        if (!got10 && s.t - t0 >= 10) { at10 += err; ++n10; got10 = true; }
      }
      atEnd += (e.Pose().translation() - h.s.back().tp).norm();
      means.push_back(sum / h.s.size());
      double hm = 0;
      for (const auto& q : h.s) hm = std::max(hm, (q.tp - h.s.front().tp).norm());
      if (hm > 0.05) { movSum += sum / h.s.size(); ++movN; } else { staSum += sum / h.s.size(); ++staN; }
      if (std::getenv("PERHOLD")) std::printf("  %s %s moved %.1f err %.1f\n", h.win.c_str(), h.serial.c_str(), hm * 100, 100 * sum / h.s.size());
      sumMean += sum / h.s.size();
      sumRot += rot / h.s.size();
    }
    // reposition events (truth: still >= 0.3 s, moving <= 3 s, still >= 0.3 s, moved >= 3 cm): the engine's position
    // change across the event against the truth's; frozen's error is the whole displacement
    double evErr = 0, evDis = 0; int evN = 0;
    for (size_t hi = 0; hi < holds.size(); ++hi) {
      const auto& h = holds[hi];
      const auto& tr = traj[hi];
      std::vector<char> still(h.s.size(), 0);
      for (size_t i = 0; i < h.s.size(); ++i) {
        const size_t a0 = i >= 12 ? i - 12 : 0, a1 = std::min(h.s.size() - 1, i + 12);
        still[i] = (h.s[a1].tp - h.s[a0].tp).norm() / std::max(1e-3, h.s[a1].t - h.s[a0].t) < 0.02;
      }
      size_t i = 0;
      while (i < h.s.size()) {
        // a still run
        size_t r0 = i; while (i < h.s.size() && still[i]) ++i;
        if (i >= h.s.size()) break;
        const size_t lastStill = i > 0 ? i - 1 : 0;
        const bool okBefore = i > r0 && h.s[lastStill].t - h.s[r0].t >= 0.3;
        size_t m0 = i; while (i < h.s.size() && !still[i]) ++i;
        if (i >= h.s.size()) break;
        size_t s0 = i; while (i < h.s.size() && still[i]) ++i;
        const bool okAfter = h.s[i - 1].t - h.s[s0].t >= 0.3, okMove = h.s[s0].t - h.s[m0].t <= 3;
        const Eigen::Vector3d tdis = h.s[i - 1].tp - h.s[lastStill].tp;
        if (okBefore && okAfter && okMove && tdis.norm() >= 0.03) {
          const Eigen::Vector3d edis = tr[i - 1] - tr[lastStill];
          evErr += (edis - tdis).norm(); evDis += tdis.norm(); ++evN;
          if (std::getenv("EVDBG")) std::printf("    event %s %s at +%.1f..%.1f s: truth %.1f cm, engine %.1f cm, error %.1f cm\n", h.win.c_str(), h.serial.c_str(),
                                               h.s[lastStill].t - h.s.front().t, h.s[i - 1].t - h.s.front().t, 100 * tdis.norm(), 100 * edis.norm(), 100 * (edis - tdis).norm());
        }
        i = s0;
      }
    }
    std::sort(means.begin(), means.end());
    const double n = double(holds.size());
    std::printf("%-44s events(%d, moved %.1f) %.2f | moving(%d) %.2f static(%d) %.2f | pos %.2f cm (median %.2f, p90 %.2f) @5s %.2f @10s %.2f end %.2f | rot %.3f deg (tilt %.3f)\n", cfg.empty() ? "(defaults)" : cfg.c_str(), evN, 100 * evDis / std::max(1, evN), 100 * evErr / std::max(1, evN), movN, 100 * movSum / std::max(1, movN), staN, 100 * staSum / std::max(1, staN),
                100 * sumMean / n, 100 * means[means.size() / 2], 100 * means[size_t(means.size() * 0.9)], 100 * at5 / std::max(1, n5),
                100 * at10 / std::max(1, n10), 100 * atEnd / n, 57.29577951308232 * sumRot / n, 57.29577951308232 * tiltSum / tiltN);
  }
}
