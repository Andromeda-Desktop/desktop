// The functions a setup file may call, as browsers define them. The names starting with __ are the helper's, native
// where a file calls often.
function alert() {}
function dnsResolve(host) {
  return __resolve(String(host));
}
function myIpAddress() {
  return __myIp();
}
function isPlainHostName(host) {
  return String(host).indexOf(".") < 0;
}
function dnsDomainIs(host, domain) {
  host = String(host);
  domain = String(domain);
  return host.length >= domain.length && host.substring(host.length - domain.length) === domain;
}
function localHostOrDomainIs(host, hostdom) {
  return host === hostdom || String(hostdom).lastIndexOf(host + ".", 0) === 0;
}
function isResolvable(host) {
  return dnsResolve(host) !== null;
}
function convert_addr(address) {
  var b = String(address).split(".");
  return ((b[0] & 0xff) << 24) | ((b[1] & 0xff) << 16) | ((b[2] & 0xff) << 8) | (b[3] & 0xff);
}
function isInNet(host, pattern, mask) {
  host = String(host);
  pattern = String(pattern);
  mask = String(mask);
  // null: the host is a name, not an address.
  var within = __inNet(host, pattern, mask);
  if (within !== null) return within;
  var ip = dnsResolve(host);
  return ip !== null && __inNet(ip, pattern, mask) === true;
}
function dnsDomainLevels(host) {
  return String(host).split(".").length - 1;
}
function shExpMatch(text, glob) {
  return __glob(String(text), String(glob));
}
var weekdayRange, dateRange, timeRange;
(function () {
  var DAYS = ["SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"];
  var MONTHS = ["JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"];

  // The arguments without a final "GMT", and the clock they are read on.
  function clock(args) {
    var list = Array.prototype.slice.call(args);
    var utc = list.length > 0 && list[list.length - 1] === "GMT";
    if (utc) list.pop();
    var now = new Date();
    return {
      args: list,
      weekday: utc ? now.getUTCDay() : now.getDay(),
      year: utc ? now.getUTCFullYear() : now.getFullYear(),
      month: utc ? now.getUTCMonth() : now.getMonth(),
      day: utc ? now.getUTCDate() : now.getDate(),
      hour: utc ? now.getUTCHours() : now.getHours(),
      minute: utc ? now.getUTCMinutes() : now.getMinutes(),
      second: utc ? now.getUTCSeconds() : now.getSeconds(),
    };
  }

  // Whether value is in from..to, which may run past the end of its cycle.
  function within(value, from, to) {
    return from <= to ? value >= from && value <= to : value >= from || value <= to;
  }

  weekdayRange = function () {
    var now = clock(arguments);
    var from = DAYS.indexOf(now.args[0]);
    var to = now.args.length > 1 ? DAYS.indexOf(now.args[1]) : from;
    return from >= 0 && to >= 0 && within(now.weekday, from, to);
  };

  function field(value) {
    if (typeof value === "string") return { kind: "month", value: MONTHS.indexOf(value) };
    return { kind: value > 31 ? "year" : "day", value: value };
  }

  dateRange = function () {
    var now = clock(arguments);
    var fields = now.args.map(field);
    var count = fields.length;
    if (count === 0) return false;
    var half = count / 2;
    var ranged =
      count % 2 === 0 &&
      fields.slice(0, half).every(function (f, i) {
        return f.kind === fields[half + i].kind;
      });
    var from = ranged ? fields.slice(0, half) : fields;
    var to = ranged ? fields.slice(half) : fields;
    var weights = { year: 10000, month: 100, day: 1 };
    var today = { year: now.year, month: now.month, day: now.day };
    function key(list) {
      return list.reduce(function (sum, f) {
        return sum + weights[f.kind] * f.value;
      }, 0);
    }
    var at = from.reduce(function (sum, f) {
      return sum + weights[f.kind] * today[f.kind];
    }, 0);
    return within(at, key(from), key(to));
  };

  timeRange = function () {
    var now = clock(arguments);
    var a = now.args;
    if (a.length === 1) return now.hour === a[0];
    if (a.length === 2) return within(now.hour, a[0], a[1]);
    var at = now.hour * 3600 + now.minute * 60 + now.second;
    if (a.length === 4) return within(at, a[0] * 3600 + a[1] * 60, a[2] * 3600 + a[3] * 60);
    if (a.length === 6) return within(at, a[0] * 3600 + a[1] * 60 + a[2], a[3] * 3600 + a[4] * 60 + a[5]);
    return false;
  };
})();
