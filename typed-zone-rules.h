#pragma once

#include "typed-values.h"
#include <cstdint>
#include <optional>

namespace typed_values {
enum class Fold { reject, earlier, later };

// Each ruleset covers an explicit interval. It comes from a selected
// publication, so replay does not consult the host clock or time-zone data.
class ZoneRules {
 using Seconds = std::int64_t;
 struct Period { Seconds from,to; int offset; };
 struct Match { Seconds instant; int offset; };
 std::string zone,version;
 std::vector<Period> periods;
 static constexpr int min_offset = -89999, max_offset = 93599;
 static constexpr int seconds_per_day = 86400;
 static constexpr int month_lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};

 static void require(bool test, const char* message) {
  if (!test) throw std::runtime_error(message);
 }
 static int days_before(int year) {
  const int full_years = year-1;
  return 365*full_years+full_years/4-full_years/100+full_years/400;
 }
 static int month_length(int year, int month) {
  return month_lengths[month-1]+(month == 2 && leap_year(year));
 }
 static Seconds wall_seconds(std::string_view date,std::string_view time) {
  const int year = number(date.substr(0,4)), month = number(date.substr(5,2));
  int days = days_before(year)+number(date.substr(8,2))-1;
  for (int i = 1; i < month; ++i) days += month_length(year,i);
  return Seconds(days)*seconds_per_day + 3600*number(time.substr(0,2)) +
         60*number(time.substr(3,2)) + number(time.substr(6,2));
 }
 static Seconds transition_second(const J& value) {
  require(value.is_string(),"Expected whole-second UTC time-zone boundary");
  const auto& text = value.get_ref<const std::string&>();
  require(text.size() == 20 && instant_valid(text),"Expected whole-second UTC time-zone boundary");
  return wall_seconds(std::string_view(text).substr(0,10),std::string_view(text).substr(11,8));
 }
 static int offset_seconds(const J& value) {
  require(value.is_number_integer(),"Expected time-zone offset in whole seconds");
  const auto seconds = value.get<double>();
  require(seconds >= min_offset && seconds <= max_offset,"Unsupported time-zone offset");
  return static_cast<int>(seconds);
 }
 static std::string zero_pad(int value, std::size_t width) {
  auto text = std::to_string(value);
  text.insert(0,width-text.size(),'0');
  return text;
 }
 static std::string utc_text(Seconds seconds,std::string_view fraction) {
  const int days = static_cast<int>(seconds/seconds_per_day);
  int year = 1, high = 10000;
  while (year+1 < high) {
   const auto middle = (year+high)/2;
   if (days_before(middle) <= days) year = middle;
   else high = middle;
  }
  int day = days-days_before(year), month = 1;
  while (day >= month_length(year,month)) { day -= month_length(year,month); ++month; }
  const int time = static_cast<int>(seconds % seconds_per_day);
  return zero_pad(year,4)+'-'+zero_pad(month,2)+'-'+zero_pad(day+1,2)+'T'+
         zero_pad(time/3600,2)+':'+zero_pad(time/60%60,2)+':'+zero_pad(time%60,2)+std::string(fraction)+'Z';
 }
public:
 explicit ZoneRules(const J& rules) {
  require(rules.is_object()&&rules.size()==6,"Invalid pinned time-zone rules");
  zone = rules.at("zone").get<std::string>();
  version = rules.at("version").get<std::string>();
  require(zone_valid(zone)&&!version.empty()&&version.size()<=48,"Invalid named time-zone rules version");
  for (char c : version)
   require(alpha(c)||digit(c)||c=='-'||c=='_'||c=='.',"Invalid named time-zone rules version");
  auto at = transition_second(rules.at("fromUtc"));
  const auto end = transition_second(rules.at("toUtc"));
  auto offset = offset_seconds(rules.at("initialOffsetSeconds"));
  const auto& changes = rules.at("transitions");
  require(at<end&&changes.is_array()&&changes.size()<=512,"Invalid time-zone rules coverage");
  for (const auto& change:changes) {
   require(change.is_object()&&change.size()==2,"Invalid time-zone transition");
   const auto next = transition_second(change.at("at"));
   require(at<next&&next<end,"Time-zone transitions must be in increasing UTC order");
   periods.push_back({at,next,offset});
   at=next;
   offset=offset_seconds(change.at("offsetSeconds"));
  }
  periods.push_back({at,end,offset});
 }
 std::size_t work() const { return periods.size(); }
 J resolve(Scalar date, Scalar time, Scalar name, Fold disambiguation) const {
  require(date.kind==Kind::date&&time.kind==Kind::time&&name.kind==Kind::zone,
          "Time-zone resolution requires a typed date, time and zone");
  require(name.text==zone,"No pinned rules for the named time zone");
  const auto local=wall_seconds(date.text,time.text);
  // Near a truncated rule boundary, an unobserved offset could make an
  // apparently unique local time ambiguous. Require complete coverage.
  require(local>=periods.front().from+max_offset&&local<periods.back().to+min_offset,
          "Local time lies outside complete pinned time-zone coverage");
  std::optional<Match> first,last;
  for (const auto& period:periods) {
   const auto utc=local-period.offset;
   if (utc<period.from||utc>=period.to) continue;
   if (!first) first=Match{utc,period.offset};
   last=Match{utc,period.offset};
  }
  require(first.has_value(),"Local time does not exist in the pinned time-zone rules");
  require(first->instant==last->instant||disambiguation!=Fold::reject,
          "Ambiguous local time requires earlier or later resolution");
  const auto chosen=disambiguation==Fold::later?*last:*first;
  return {{"date",encode(Kind::date,std::string(date.text))},{"time",encode(Kind::time,std::string(time.text))},
          {"zone",encode(Kind::zone,zone)},{"zoneRulesVersion",version},{"offsetSeconds",chosen.offset},
          {"instant",encode(Kind::instant,utc_text(chosen.instant,time.text.substr(8)))}};
 }
};
}
