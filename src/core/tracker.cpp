/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tracker.h"

#include <algorithm>
#include <cmath>

namespace blurry {

static constexpr float kConfirmScore = 0.7f;

static Rect join(const Rect &a, const Rect &b)
{
	const float x = std::min(a.x, b.x), y = std::min(a.y, b.y);
	return {x, y, std::max(a.x + a.w, b.x + b.w) - x, std::max(a.y + a.h, b.y + b.h) - y};
}

static Rect grow(const Rect &r, float k)
{
	return {r.x - r.w * (k - 1) / 2, r.y - r.h * (k - 1) / 2, r.w * k, r.h * k};
}

static Rect moved(Rect r, float dx, float dy)
{
	r.x += dx;
	r.y += dy;
	return r;
}

/* True when a face was last seen going out through one side of the picture. Someone
 * leaning in overlaps several sides, or is very large, and has not left. */
static bool is_leaving(const Rect &b, float vx, float vy, int width, int height)
{
	const float out[4] = {-b.x / b.w, (b.x + b.w - width) / b.w, -b.y / b.h, (b.y + b.h - height) / b.h};
	const float speed[4] = {-vx / b.w, vx / b.w, -vy / b.h, vy / b.h};
	int side = -1;
	for (int i = 0; i < 4; i++) {
		/* A face hurrying out is often last seen just before it reaches the edge. */
		const bool about_to = speed[i] > 1.0f && out[i] > -0.15f && out[i] + speed[i] * 0.15f > 0.02f;
		if (out[i] <= 0.02f && !about_to)
			continue;
		if (side >= 0)
			return false;
		side = i;
	}
	if (side < 0 || b.w > width * 0.6f || b.h > height * 0.8f)
		return false;
	return out[side] > 0.25f || speed[side] > 0.3f;
}

static float shared_area(const Rect &a, const Rect &b)
{
	const float w = std::min(a.x + a.w, b.x + b.w) - std::max(a.x, b.x);
	const float h = std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y);
	return w > 0 && h > 0 ? w * h / std::min(a.w * a.h, b.w * b.h) : 0;
}

void Tracker::reset()
{
	const TrackRules keep = rules;
	const int id = next_id; /* never reuse a number: the lock window may still hold one */
	*this = Tracker();
	rules = keep;
	next_id = id;
}

void Tracker::set_rules(const TrackRules &r)
{
	const bool changed = r.only_me != rules.only_me;
	rules = r;
	if (changed) /* start over: every face is unknown again */
		reset();
}

/* Forgets who a face is. Only a fresh set of checks can clear it again. */
void Tracker::doubt(Track &t)
{
	if (t.who == Who::kGuest)
		t.who = Who::kUnknown;
	t.scores.clear();
	t.doubts++;
	t.shaky = true;
	t.was_guest = false;
}

void Tracker::interrupted()
{
	for (Track &t : tracks)
		doubt(t);
}

bool Tracker::me_elsewhere(const Track &t) const
{
	return std::any_of(tracks.begin(), tracks.end(), [&](const Track &o) {
		return o.id != t.id && o.who == Who::kMe && !o.shaky && last_time - o.seen < 0.2;
	});
}

bool Tracker::next_check(Check &check) const
{
	const Track *best = nullptr;
	double most = 0;
	if (!rules.only_me)
		return false;
	for (const Track &t : tracks) {
		if (t.seen != last_time)
			continue;
		/* Unknown faces first; people already identified twice a second. */
		const double wait = last_time - t.checked;
		const double due = t.who == Who::kUnknown ? 0.06 : t.who == Who::kMe && (t.shaky || me_elsewhere(t)) ? 0.2 : 0.5;
		if (wait < due)
			continue;
		const double urgency = wait / due;
		if (!best || urgency > most) {
			best = &t;
			most = urgency;
		}
	}
	if (!best)
		return false;
	check = {best->id, best->doubts, best->last};
	return true;
}

void Tracker::report(const Check &check, float similarity, bool good)
{
	auto it = std::find_if(tracks.begin(), tracks.end(), [&](const Track &t) { return t.id == check.track; });
	if (it == tracks.end() || it->doubts != check.doubts)
		return;
	Track &t = *it;
	t.checked = last_time;

	if (similarity >= kSurelyMe) {
		t.who = Who::kMe;
		t.shaky = false;
		t.misses = 0;
		t.scores.clear();
		searching = false;
		lost_me = false;
		lost = 0;
		/* Any other place I was last seen is out of date. */
		tracks.erase(std::remove_if(tracks.begin(), tracks.end(),
					    [&](const Track &o) {
						    return o.id != check.track && o.who == Who::kMe && last_time - o.seen > 0.2;
					    }),
			     tracks.end());
		return;
	}
	if (similarity >= kMaybeMe) {
		doubt(t);
		return;
	}
	if (!good)
		return; /* says nothing either way */

	const bool elsewhere = me_elsewhere(t);
	if (t.who == Who::kMe) {
		/* An unbroken track stays me, whatever I put on. */
		if (!t.shaky && !elsewhere)
			return;
		if (++t.misses >= (elsewhere ? kGuestChecks : 2 * kGuestChecks)) {
			t.who = Who::kUnknown;
			t.misses = 0;
		}
		return;
	}
	t.scores.push_back(similarity);
	if (t.scores.size() > kStrictChecks)
		t.scores.erase(t.scores.begin());
	const size_t need = elsewhere ? kGuestChecks : kStrictChecks;
	if (t.who == Who::kUnknown && t.scores.size() >= need) {
		float sum = 0;
		for (size_t i = t.scores.size() - need; i < t.scores.size(); i++)
			sum += t.scores[i];
		if (sum / need < (elsewhere ? kGuestAverage : kStrictAverage)) {
			t.who = Who::kGuest;
			/* The unidentified person who vanished here was this guest. */
			if (lost > 0 && shared_area(grow(lost_place, 2.0f), t.raw) > 0.3f)
				lost = 0;
		}
	}
}

std::vector<Tracker::Face> Tracker::visible() const
{
	std::vector<Face> out;
	for (const Track &t : tracks)
		if (t.seen == last_time)
			out.push_back({t.id, t.who, t.last});
	return out;
}

/* A slow camera may drop one picture without everyone becoming unknown. */
double Tracker::longest_gap() const
{
	return std::clamp(pace * 2.5, 0.2, 0.25);
}

bool Tracker::me_found() const
{
	return std::any_of(tracks.begin(), tracks.end(), [](const Track &t) { return t.who == Who::kMe; });
}

Analysis Tracker::update(uint64_t frame, double time, int width, int height, const std::vector<Detection> &found)
{
	/* After a stall nobody was looking, so faces were not missing during that time. */
	if (last_time > 0 && time - last_time > longest_gap()) {
		interrupted();
		for (Track &t : tracks)
			t.seen += time - last_time - 0.1;
	} else if (last_time > 0) {
		pace += (time - last_time - pace) * 0.1;
	}
	const float dt = last_time > 0 ? (float)std::clamp(time - last_time, 0.001, 1.0) : 0.033f;
	last_time = time;

	/* Pair each face with the nearest prediction, closest pairs first. */
	struct Pair {
		float cost;
		size_t track, face;
	};
	std::vector<Pair> pairs;
	for (size_t t = 0; t < tracks.size(); t++) {
		const float gone = (float)std::min(time - tracks[t].seen, 0.25);
		const Rect p = moved(tracks[t].raw, tracks[t].vx * gone, tracks[t].vy * gone);
		for (size_t f = 0; f < found.size(); f++) {
			const Rect &b = found[f].box;
			const float ratio = std::max(p.w / b.w, b.w / p.w);
			const float dx = (p.x + p.w / 2) - (b.x + b.w / 2), dy = (p.y + p.h / 2) - (b.y + b.h / 2);
			const float cost = std::hypot(dx, dy) / std::max(p.w, b.w);
			if (ratio < 2.5f && cost < 1.2f)
				pairs.push_back({cost, t, f});
		}
	}
	std::sort(pairs.begin(), pairs.end(), [](const Pair &a, const Pair &b) { return a.cost < b.cost; });

	std::vector<bool> track_used(tracks.size()), face_used(found.size());
	for (const Pair &p : pairs) {
		if (track_used[p.track] || face_used[p.face])
			continue;
		track_used[p.track] = face_used[p.face] = true;
		Track &t = tracks[p.track];
		const Detection &d = found[p.face];
		t.path = {};
		const float since = (float)std::max(time - t.seen, 0.001);
		const float nvx = ((d.box.x + d.box.w / 2) - (t.raw.x + t.raw.w / 2)) / since;
		const float nvy = ((d.box.y + d.box.h / 2) - (t.raw.y + t.raw.h / 2)) / since;
		/* A jump, a gap or a sudden change of size may mean a different person. */
		const float jump = std::hypot(nvx, nvy) * since / std::max(1.0f, t.raw.w);
		const float resize = std::max(t.raw.w / d.box.w, d.box.w / t.raw.w);
		const float look = same_look(t.last, d);
		lowest_look = std::min(lowest_look, look);
		if (look < kSameLook && t.who != Who::kMe) /* I may put on glasses and still be me */
			doubt(t);
		if (jump > 0.5f || resize > 1.5f || time - t.seen > longest_gap())
			doubt(t);
		t.last = d;
		t.vx += (nvx - t.vx) * 0.5f;
		t.vy += (nvy - t.vy) * 0.5f;
		t.raw = d.box;
		const float k = 1.0f - std::exp(-dt / 0.08f);
		t.smooth.x += (d.box.x - t.smooth.x) * k;
		t.smooth.y += (d.box.y - t.smooth.y) * k;
		t.smooth.w += (d.box.w - t.smooth.w) * k;
		t.smooth.h += (d.box.h - t.smooth.h) * k;
		if (std::fabs(t.smooth.w - t.size) > t.size * 0.15f)
			t.size = t.smooth.w;
		t.seen = time;
		t.leaving = is_leaving(d.box, t.vx, t.vy, width, height);
		const bool was = t.confirmed();
		if (d.score >= kConfirmScore)
			t.hits++;
		if (!was && t.confirmed() && !rules.only_me) { /* when locked, only report() ends a search */
			searching = false;
			/* Either this is a face that moved too fast to follow, so its old track is
			 * not a second, missing person, or it is someone who was lost. */
			auto old = std::find_if(tracks.begin(), tracks.end(),
						[&](const Track &o) { return o.id == t.replaces && o.seen < time - 0.1; });
			if (t.replaces && old != tracks.end())
				old->hits = 0;
			else if (lost > 0)
				lost--;
		}
	}
	for (size_t f = 0; f < found.size(); f++) {
		if (face_used[f])
			continue;
		Track t;
		t.id = next_id++;
		t.raw = t.smooth = found[f].box;
		t.last = found[f];
		t.checked = time - 1;
		t.size = found[f].box.w;
		t.hits = found[f].score >= kConfirmScore ? 1 : 0;
		t.seen = time;
		/* It may be a known face that moved too fast to follow. Cover the path from
		 * there as well. The old place keeps its own cover, in case it is not. */
		float nearest = 5.0f;
		for (size_t o = 0; o < track_used.size(); o++) {
			if (track_used[o] || time - tracks[o].seen > 0.3)
				continue;
			const Rect &b = tracks[o].raw;
			const float away = std::hypot(b.x + b.w / 2 - t.raw.x - t.raw.w / 2,
						      b.y + b.h / 2 - t.raw.y - t.raw.h / 2) / std::max(b.w, t.raw.w);
			if (away < nearest) {
				nearest = away;
				t.path = b;
				t.replaces = tracks[o].confirmed() ? tracks[o].id : 0;
			}
		}
		tracks.push_back(t);
	}

	/* When faces touch, either track may end up on the other person. */
	for (size_t i = 0; i < tracks.size(); i++)
		for (size_t j = i + 1; j < tracks.size(); j++)
			if (shared_area(grow(tracks[i].raw, 1.15f), grow(tracks[j].raw, 1.15f)) > 0.05f) {
				doubt(tracks[i]);
				doubt(tracks[j]);
			}
	for (Track &t : tracks)
		if (time - t.seen > longest_gap() && t.who == Who::kGuest) {
			doubt(t);
			t.was_guest = true;
		}

	/* A face that vanished keeps its cover for a while. After that it either left, or
	 * is still there unseen, and then only hiding everything is safe. */
	const bool me_here = std::any_of(tracks.begin(), tracks.end(), [&](const Track &t) {
		return t.who == Who::kMe && time - t.seen <= kHoldSeconds;
	});
	for (size_t i = 0; i < tracks.size();) {
		const Track &t = tracks[i];
		if (time - t.seen <= kHoldSeconds) {
			i++;
			continue;
		}
		if (!rules.only_me) {
			if (t.confirmed() && !t.leaving)
				lost++;
		} else if (t.who == Who::kMe) {
			if (!t.leaving && rules.keep_area) {
				i++; /* cover the last place until I am found again */
				continue;
			}
			lost_me = lost_me || !t.leaving;
		} else if (t.confirmed() && !t.leaving && !me_here && !t.was_guest) {
			lost = 1;
			lost_place = t.raw;
		}
		tracks.erase(tracks.begin() + i);
	}

	Analysis a;
	a.frame = frame;
	a.whole_frame = searching || lost > 0 || lost_me;
	for (const Track &t : tracks) {
		if (rules.only_me && t.who == Who::kGuest)
			continue;
		/* A guest who turned away is not worth covering for long. */
		if (rules.only_me && t.was_guest && t.who == Who::kUnknown && time - t.seen > 0.5)
			continue;
		TrackedFace face;
		face.track = t.id;
		face.size = t.size;
		face.box = join(t.raw, t.smooth);
		if (t.path.w > 0)
			face.box = join(face.box, t.path);
		/* Heads seen from the side give narrow boxes. */
		const float wide = face.box.h * 0.8f;
		if (face.box.w < wide)
			face.box = {face.box.x - (wide - face.box.w) / 2, face.box.y, wide, face.box.h};
		const float gone = (float)(time - t.seen);
		if (gone > 0) {
			/* It may have carried on moving, or stopped: cover the whole path, and
			 * widen it in case it turned back. */
			const float glide = std::min(gone, 1.0f);
			face.box = join(face.box, moved(face.box, t.vx * glide, t.vy * glide));
			face.box = grow(face.box, 1.0f + 0.6f * std::min(1.0f, gone / 0.5f));
		}
		a.faces.push_back(face);
	}
	return a;
}

bool plan_frame(const std::deque<Analysis> &known, uint64_t frame, float coverage, int intensity, Plan &plan)
{
	size_t after = 0;
	while (after < known.size() && known[after].frame < frame)
		after++;
	if (after == known.size())
		return false;
	const bool exact = known[after].frame == frame;
	plan = Plan();
	if (!exact && after == 0)
		return true; /* nothing before it to join up with: whole frame */
	const size_t before = exact ? (after > 0 ? after - 1 : 0) : after - 1;
	plan.whole_frame = known[after].whole_frame || known[before].whole_frame;
	if (plan.whole_frame)
		return true;

	/* Join each face's place just before and after this frame. A face first seen in a
	 * later frame was probably already there, so cover where it turned up. */
	std::vector<TrackedFace> faces;
	for (size_t i = before; i < known.size(); i++) {
		for (const TrackedFace &f : known[i].faces) {
			auto have = std::find_if(faces.begin(), faces.end(),
						 [&](const TrackedFace &o) { return o.track == f.track; });
			if (have == faces.end()) {
				faces.push_back(f);
				if (i > after)
					faces.back().box = grow(f.box, 1.3f);
			} else if (i <= after) {
				have->box = join(have->box, f.box);
				have->size = f.size;
			}
		}
	}
	for (const TrackedFace &f : faces)
		plan.regions.push_back(face_region(f.box, f.size, coverage, intensity));
	return true;
}

} // namespace blurry
