# spinel-race: the command line (DESIGN.md §5.6).
#
# Built with Spinel (make build) into build/spinel-race; bin/spinel-race
# runs it. It needs no CRuby. The old forms still work:
#
#   spinel-race prog.rb [-o OUT]              build OUT (default: prog)
#   spinel-race --run prog.rb [ARGS]          build into a temporary dir and run
#
# and the commands:
#
#   build prog.rb [-o OUT] [--no-tsan]        build (--no-tsan: build/sched.o, no TSan)
#   run prog.rb [ARGS]                        build and run
#   hunt prog.rb [--schedules=N] [--policy=P] [--jobs=J] [--mode=race|fuzz]
#        [--engines=E] [--timeout=S] [--expect=CODE] [--minimize] [--coverage] [-- ARGS]
#                                             try N schedules in parallel, sum up
#   replay prog.rb FILE [--no-tsan] [-- ARGS] run a recorded schedule again
#   minimize prog.rb FILE [--mode=race|fuzz]  the same failure with fewer switches
#   confirm prog.rb --pair=A,B | --atom=R,W[,O] | --deadlock=A1>B1,A2>B2 [-- ARGS]
#                                             steer a run into a reported bug
#   report [--format=text|sarif] IN.jsonl [-o OUT]
#   predict prog.rb [--schedule=FILE] [--confirm] | predict TRACE
#   explore prog.rb [--bound=K] [--max-runs=N] [--mode=race|fuzz] [-- ARGS]
#   show prog.rb FILE [--html=OUT]            a schedule, one column per thread
#   coverage prog.rb [--schedules=N]          reads-from pairs the schedules make
#
# SPINEL_DIR names the Spinel checkout; SPINEL_RACE_DIR the work directory
# (default .spinel-race: schedules/, reports/, traces/, corpus/, bin/).
require "json"
require "digest"

HOME = ENV["SPINEL_RACE_HOME"] || "."
SPINEL_DIR = ENV["SPINEL_DIR"] || (HOME + "/spinel")
CC = ENV["CC"] || "clang"
WORK = ENV["SPINEL_RACE_DIR"] || ".spinel-race"
TMPDIR = ENV["TMPDIR"] || "/tmp"
RACE_STATUS = 66

def die(msg, code = 2)
  STDERR.puts "spinel-race: #{msg}"
  exit code
end

def q(s)
  "'" + s.gsub("'", "'\\\\''") + "'"
end

$tmp_n = 0
def mktmp
  $tmp_n += 1
  d = "#{TMPDIR}/spinel-race.#{Process.pid}.#{$tmp_n}"
  system("rm -rf #{q(d)}; mkdir -p #{q(d)}")
  d
end

def mkdir_p(d)
  system("mkdir -p #{q(d)}")
end

def rm_rf(p)
  system("rm -rf #{q(p)}")
end

# Runs a shell command; answers [ok, output (stdout and stderr)].
def capture(cmd)
  d = mktmp
  f = d + "/out"
  ok = system("#{cmd} >#{q(f)} 2>&1")
  out = File.exist?(f) ? File.read(f) : ""
  rm_rf(d)
  [ok, out]
end

def ncpu
  n = `nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null`.to_i
  n < 1 ? 1 : n
end

# ---- building ----

def bridge(tsan)
  HOME + "/build/" + (tsan ? "race.o" : "sched.o")
end

def build(rb, out, tsan)
  spinel = SPINEL_DIR + "/spinel"
  rt = SPINEL_DIR + "/lib/libspinel_rt_mt_ev.a"
  [spinel, rt, bridge(tsan)].each do |f|
    die("#{f} is missing; run make build") unless File.exist?(f)
  end
  die("no such file: #{rb}") unless File.exist?(rb)
  d = mktmp
  name = File.basename(rb, ".rb")
  c = "#{d}/#{name}.c"
  ok, log = capture("#{q(spinel)} --instrument=access -c #{q(rb)} -o #{q(c)}")
  unless ok
    STDERR.print log
    rm_rf(d)
    exit 1
  end
  ok, recipe = capture("#{q(spinel)} --instrument=access --print-build #{q(rb)}")
  unless recipe.include?("SP_THREADS") || File.read(c).include?("SP_THREADS")
    rm_rf(d)
    die("#{rb} uses no Thread; there is nothing to check")
  end
  flags = ""
  libs = ""
  recipe.each_line do |line|
    w = line.split
    next if w.size < 2
    flags += " " + w[1] if w[0] == "cflag" || w[0] == "define"
    flags += " -I" + w[1] if w[0] == "include"
    libs += " " + w[1] if w[0] == "lib" || w[0] == "object" || w[0] == "link"
  end
  # the program's C is not compiled with -fsanitize=thread: only the link is
  ok, log = capture("#{CC} -O1 -g#{flags} -DSP_EVENT_HOOKS -w -c #{q(c)} -o #{q(d + "/" + name + ".o")}")
  unless ok
    STDERR.print log
    rm_rf(d)
    exit 1
  end
  ok, log = capture("#{CC} #{q(d + "/" + name + ".o")} #{q(bridge(tsan))} #{q(rt)}#{libs}#{tsan ? " -fsanitize=thread" : ""} -o #{q(out)}")
  rm_rf(d)
  unless ok
    STDERR.print log
    exit 1
  end
end

# The binary of prog.rb in WORK/bin, built again when the program or the
# bridge is newer.
def program_bin(rb, tsan)
  mkdir_p(WORK + "/bin")
  out = "#{WORK}/bin/#{File.basename(rb, ".rb")}-#{tsan ? "race" : "sched"}"
  fresh = File.exist?(out) && File.mtime(out).to_i >= File.mtime(rb).to_i &&
          File.mtime(out).to_i >= File.mtime(bridge(tsan)).to_i
  build(rb, out, tsan) unless fresh
  out
end

# ---- running ----

class Result
  attr_accessor :status, :signal, :out, :err, :timeout
  def initialize
    @status = 0
    @signal = 0
    @out = ""
    @err = ""
    @timeout = false
  end
end

# Runs bin with env (an Array of "K=V") and a time limit; stdout and stderr
# go to files under dir with the given stem.
def run_bin(bin, args, env, timeout, dir, stem)
  outf = "#{dir}/#{stem}.out"
  errf = "#{dir}/#{stem}.err"
  cmd = env.map { |e| q(e) }.join(" ")
  cmd = "env #{cmd} perl -e 'alarm shift; exec @ARGV' #{timeout} #{q(bin)}"
  args.each { |a| cmd += " " + q(a) }
  # $? is one for the whole process in Spinel: hunt and minimize run this
  # from several threads, so the status is the one wait2 reaped
  _, st = Process.wait2(Process.spawn("#{cmd} >#{q(outf)} 2>#{q(errf)} </dev/null"))
  r = Result.new
  if st.exitstatus
    r.status = st.exitstatus
  else
    r.signal = st.termsig || 0
    r.status = 128 + r.signal
    r.timeout = r.signal == 14
  end
  r.out = File.exist?(outf) ? File.read(outf) : ""
  r.err = File.exist?(errf) ? File.read(errf) : ""
  r
end

# What a failed run failed with, the same across schedules: the reports'
# titles and places, or the exception line with its numbers left out.
def failure_key(r, expect)
  return "" if r.status == expect && !r.err.include?("\nspinel-race: ") && !r.err.start_with?("spinel-race: ")
  lines = []
  title = ""
  r.err.each_line do |l|
    if l.start_with?("spinel-race: ")
      title = l.chomp.sub(/^spinel-race: /, "")
      next unless title.include?("race") || title.include?("deadlock") || title.include?("atomicity")
      lines.push(title)
    elsif title != "" && l =~ /^  [a-z].* at ([^ ]+) by /
      lines.push("  " + $1)
    end
  end
  return lines.uniq.join("\n") unless lines.empty?
  return "timeout (a hang or a deadlock)" if r.timeout
  last = ""
  r.err.each_line do |l|
    next if l.start_with?("spinel: ") || l.start_with?("\t") || l.strip == ""
    last = l.chomp
  end
  last = last.gsub(/0x[0-9a-f]+/, "0x?").gsub(/\d+/, "N")
  r.signal > 0 ? "signal #{r.signal}: #{last}" : "exit #{r.status}: #{last}"
end

def short(key)
  first = key.split("\n")[0] || ""
  rest = key.split("\n").size - 1
  rest > 0 ? "#{first} (#{key.split("\n")[1..].map(&:strip).join(", ")})" : first
end

# The policy string for one seed: "pct:3:16" and 7 -> "pct:7:3:16".
def with_seed(policy, seed)
  i = policy.index(":")
  i ? "#{policy[0, i]}:#{seed}:#{policy[i + 1..]}" : "#{policy}:#{seed}"
end

# replay v2 (DESIGN.md §6.1)
def sched_decode(text)
  out = ""
  body = false
  text.each_line do |line|
    unless body
      next if line.start_with?("spinel-sched") || line.start_with?("program ") || line.start_with?("spinel ") ||
              line.start_with?("policy ") || line.start_with?("choices ") || line.strip == ""
      body = true
    end
    line.split.each do |tok|
      if tok.include?("*")
        d = tok[0]
        tok[2..].to_i.times { out += d }
      else
        out += tok
      end
    end
  end
  out
end

def sched_encode(choices, policy, header)
  s = "spinel-sched 2\n" + header + "policy #{policy}\nchoices #{choices.size}\n"
  line = ""
  i = 0
  n = choices.size
  while i < n
    j = i
    j += 1 while j < n && choices[j] == choices[i]
    tok = ""
    if j - i >= 3
      tok = "#{choices[i]}*#{j - i}"
    else
      j = i
      while j < n && j - i < 24
        e = j
        e += 1 while e < n && choices[e] == choices[j]
        break if e - j >= 3
        j = e
      end
      j = i + 24 if j - i > 24
      tok = choices[i, j - i]
    end
    if line.size + tok.size + 1 > 72 && line != ""
      s += line + "\n"
      line = ""
    end
    line = line == "" ? tok : line + " " + tok
    i = j
  end
  s + line + "\n"
end

def spinel_version
  ok, v = capture("#{q(SPINEL_DIR + "/spinel")} --version")
  ok ? v.strip : "unknown"
end

# The header lines the CLI adds to a schedule the bridge wrote.
def stamp_schedule(path, rb)
  return unless File.exist?(path)
  text = File.read(path)
  return if text.include?("\nprogram ")
  sha = Digest::SHA256.hexdigest(File.read(rb))[0, 16]
  head = "program #{File.basename(rb)} sha256=#{sha}\nspinel #{spinel_version}\n"
  rest = text.sub(/\Aspinel-sched 2\n/, "")
  File.write(path, "spinel-sched 2\n" + head + rest)
end

def check_schedule(path, rb)
  text = File.read(path)
  text.each_line do |l|
    next unless l.start_with?("program ")
    sha = Digest::SHA256.hexdigest(File.read(rb))[0, 16]
    STDERR.puts "spinel-race: #{path} was recorded for another version of #{File.basename(rb)}" unless l.include?("sha256=#{sha}")
  end
  pol = ""
  n = -1
  text.each_line do |l|
    pol = l.chomp[7..] if l.start_with?("policy ")
    n = l.chomp[8..].to_i if l.start_with?("choices ")
  end
  got = sched_decode(text).size
  STDERR.puts "spinel-race: #{path} says #{n} choices and has #{got}" if n >= 0 && n != got
  pol
end

# ---- the commands ----

def split_args(argv)
  i = argv.index("--")
  i ? [argv[0, i], argv[i + 1..]] : [argv, []]
end

def opt(args, name, default)
  v = default
  args.each { |a| v = a[name.size + 3..] if a.start_with?("--#{name}=") }
  v
end

def flag(args, name)
  args.include?("--#{name}")
end

def positional(args)
  out = []
  skip = false
  args.each do |a|
    if skip
      skip = false
    elsif a == "-o"
      skip = true
    elsif !a.start_with?("--")
      out.push(a)
    end
  end
  out
end

def cmd_build(args)
  pos = positional(args)
  die("usage: spinel-race build prog.rb [-o OUT] [--no-tsan]") if pos.empty?
  rb = pos[0]
  out = File.basename(rb, ".rb")
  i = args.index("-o")
  out = args[i + 1] if i && args[i + 1]
  build(rb, out, !flag(args, "no-tsan"))
end

def exec_status(r)
  print r.out
  STDERR.print r.err
  exit r.status
end

def cmd_run(argv, tsan)
  die("usage: spinel-race run prog.rb [ARGS]") if argv.empty?
  rb = argv[0]
  d = mktmp
  bin = "#{d}/#{File.basename(rb, ".rb")}"
  build(rb, bin, tsan)
  cmd = q(bin)
  argv[1..].each { |a| cmd += " " + q(a) }
  system(cmd)
  st = $?
  rm_rf(d)
  exit(st.exitstatus || 128 + (st.termsig || 0))
end

class Hunt
  attr_reader :fails, :ok, :keys, :first_sched, :count
  def initialize
    @lock = Mutex.new
    @fails = 0
    @ok = 0
    @keys = []
    @first_sched = {}
    @count = {}
  end

  def add(key, sched)
    @lock.synchronize do
      if key == ""
        @ok += 1
      else
        @fails += 1
        unless @count.key?(key)
          @keys.push(key)
          @count[key] = 0
          @first_sched[key] = sched
        end
        @count[key] += 1
      end
    end
  end
end

def cmd_hunt(argv)
  args, pargs = split_args(argv)
  pos = positional(args)
  die("usage: spinel-race hunt prog.rb [--schedules=N] [--policy=P] [--jobs=J] [--mode=race|fuzz]") if pos.empty?
  rb = pos[0]
  n = opt(args, "schedules", "100").to_i
  policy = opt(args, "policy", "random")
  jobs = opt(args, "jobs", ncpu.to_s).to_i
  mode = opt(args, "mode", "race")
  engines = opt(args, "engines", "")
  timeout = opt(args, "timeout", "60")
  expect = opt(args, "expect", "0").to_i
  die("--mode is race or fuzz") unless mode == "race" || mode == "fuzz"
  name = File.basename(rb, ".rb")
  bin = program_bin(rb, mode == "race")
  %w[schedules reports runs corpus].each { |d| mkdir_p("#{WORK}/#{d}") }
  reports = "#{WORK}/reports/#{name}.jsonl"
  File.write(reports, "")
  rff = policy == "rff" || policy.start_with?("rff:")
  cover = flag(args, "coverage") || rff
  t0 = Time.now.to_f
  h = Hunt.new
  pairs = {}
  plock = Mutex.new
  corpus = [""]
  seeds = Queue.new
  (1..n).each { |s| seeds << s }
  jobs.times { seeds << 0 }
  workers = jobs.times.map do
    Thread.new do
      loop do
        seed = seeds.pop
        break if seed == 0
        sched = "#{WORK}/schedules/#{name}-#{seed}.sched"
        pol = with_seed(rff ? "rff" : policy, seed)
        if rff
          # an abstract schedule: a corpus entry with one reads-from pair added or flipped
          base = ""
          known = []
          plock.synchronize do
            base = corpus[seed % corpus.size]
            known = pairs.keys
          end
          lines = base.split("\n")
          unless known.empty?
            pick = known[(seed * 7919) % known.size]
            sign = seed.even? ? "+" : "-"
            lines.push("#{sign} #{pick}")
          end
          lines.delete_at((seed * 31) % lines.size) if lines.size > 4
          af = "#{WORK}/corpus/#{name}-#{seed}.rff"
          File.write(af, lines.join("\n") + "\n")
          pol = "rff:#{seed}@#{af}"
        end
        env = ["SPINEL_SCHED=#{pol}", "SPINEL_SCHED_LOG=#{sched}", "SPINEL_RACE_REPORT=jsonl:#{reports}",
               "SPINEL_RACE_DIR=#{WORK}"]
        env.push("SPINEL_RACE_ENGINES=#{engines}") if engines != ""
        cov = "#{WORK}/runs/#{name}-#{seed}.cov"
        env.push("SPINEL_RACE_COVERAGE=#{cov}") if cover
        r = run_bin(bin, pargs, env, timeout, "#{WORK}/runs", "#{name}-#{seed}")
        key = failure_key(r, expect)
        if cover && File.exist?(cov)
          fresh = 0
          File.read(cov).each_line do |l|
            k = l.chomp
            next if k == ""
            plock.synchronize do
              unless pairs.key?(k)
                pairs[k] = true
                fresh += 1
              end
            end
          end
          File.delete(cov)
          if rff && fresh > 0
            af = "#{WORK}/corpus/#{name}-#{seed}.rff"
            plock.synchronize { corpus.push(File.read(af)) } if File.exist?(af)
          end
        end
        if key == ""
          File.delete(sched) if File.exist?(sched)
          ["out", "err"].each { |x| f = "#{WORK}/runs/#{name}-#{seed}.#{x}"; File.delete(f) if File.exist?(f) }
        else
          stamp_schedule(sched, rb)
        end
        h.add(key, sched)
      end
    end
  end
  workers.each(&:join)
  dt = Time.now.to_f - t0
  puts "spinel-race hunt: #{n} schedules of #{rb} (#{policy}, #{mode}, #{jobs} jobs) in #{format("%.1f", dt)} s"
  puts "  #{h.ok} ok, #{h.fails} failed" + (h.keys.empty? ? "" : " (#{h.keys.size} kind#{h.keys.size == 1 ? "" : "s"})")
  h.keys.each do |k|
    puts "  FAIL #{short(k)}"
    puts "       #{h.count[k]} schedule#{h.count[k] == 1 ? "" : "s"}; first: #{h.first_sched[k]}"
  end
  uniq = {}
  File.read(reports).each_line do |l|
    next if l.strip == ""
    j = JSON.parse(l)
    uniq[j["stable_fingerprint"].to_s] = true
  end
  puts "  reports: #{uniq.size} unique, in #{reports}" unless uniq.empty?
  puts "  reads-from pairs: #{pairs.size}" if cover
  puts "  corpus: #{corpus.size} abstract schedules" if rff
  if flag(args, "minimize")
    h.keys.each do |k|
      puts "minimizing #{h.first_sched[k]}"
      minimize(rb, h.first_sched[k], mode, pargs, jobs, 200, timeout)
    end
  end
  races = h.keys.any? { |k| k.include?("race") || k.include?("deadlock") || k.include?("atomicity") }
  exit(races ? RACE_STATUS : h.fails > 0 ? 1 : 0)
end

def cmd_replay(argv)
  args, pargs = split_args(argv)
  pos = positional(args)
  die("usage: spinel-race replay prog.rb FILE [--no-tsan] [-- ARGS]") if pos.size < 2
  rb = pos[0]
  file = pos[1]
  die("no such schedule: #{file}") unless File.exist?(file)
  check_schedule(file, rb)
  bin = program_bin(rb, !flag(args, "no-tsan"))
  cmd = "SPINEL_SCHED=#{q("replay:@" + file)} #{q(bin)}"
  pargs.each { |a| cmd += " " + q(a) }
  system(cmd)
  st = $?
  exit(st.exitstatus || 128 + (st.termsig || 0))
end

# ---- minimizing (DESIGN.md §5.4.4) ----

def try_schedule(bin, choices, policy, pargs, dir, stem, timeout)
  f = "#{dir}/#{stem}.sched"
  log = "#{dir}/#{stem}.log"
  File.write(f, sched_encode(choices, policy, ""))
  r = run_bin(bin, pargs, ["SPINEL_SCHED=shrink:@#{f}", "SPINEL_SCHED_LOG=#{log}", "SPINEL_RACE_DIR=#{WORK}"],
              timeout, dir, stem)
  got = File.exist?(log) ? sched_decode(File.read(log)) : choices
  [r, got]
end

def switches(choices)
  choices.count("^0")
end

def minimize(rb, file, mode, pargs, jobs, max_runs, timeout)
  bin = program_bin(rb, mode == "race")
  policy = check_schedule(file, rb)
  dir = mktmp
  cur = sched_decode(File.read(file))
  r0, cur = try_schedule(bin, cur, policy, pargs, dir, "first", timeout)
  key = failure_key(r0, 0)
  if key == ""
    rm_rf(dir)
    die("#{file} does not fail under shrink: nothing to keep", 1)
  end
  runs = 1
  n = 2
  loop do
    idx = []
    cur.size.times { |i| idx.push(i) if cur[i] != "0" }
    break if idx.size == 0 || runs >= max_runs
    n = idx.size if n > idx.size
    size = (idx.size + n - 1) / n
    chunks = []
    k = 0
    while k < idx.size
      chunks.push(idx[k, size])
      k += size
    end
    found = ""
    # each candidate leaves one chunk of switches out; tried in parallel
    batch = Queue.new
    chunks.each_index { |c| batch << c }
    jobs.times { batch << -1 }
    lock = Mutex.new
    ws = jobs.times.map do
      Thread.new do
        loop do
          c = batch.pop
          break if c < 0
          done = false
          lock.synchronize { done = found != "" || runs >= max_runs; runs += 1 unless done }
          next if done
          cand = cur.dup
          chunks[c].each { |i| cand[i] = "0" }
          r, got = try_schedule(bin, cand, policy, pargs, dir, "c#{c}", timeout)
          if failure_key(r, 0) == key
            lock.synchronize { found = got if found == "" || switches(got) < switches(found) }
          end
        end
      end
    end
    ws.each(&:join)
    if found != "" && switches(found) < switches(cur)
      cur = found
      n = n > 2 ? n - 1 : 2
    else
      break if n >= idx.size
      n = n * 2 > idx.size ? idx.size : n * 2
    end
  end
  out = file.sub(/\.sched\z/, "") + ".min.sched"
  sha = Digest::SHA256.hexdigest(File.read(rb))[0, 16]
  File.write(out, sched_encode(cur, policy, "program #{File.basename(rb)} sha256=#{sha}\nspinel #{spinel_version}\n"))
  rm_rf(dir)
  puts "spinel-race minimize: #{switches(sched_decode(File.read(file)))} switches -> #{switches(cur)} (#{runs} runs), in #{out}"
  puts "  fails with: #{short(key)}"
  describe_switches(rb, out, pargs, timeout)
  out
end

def cmd_minimize(argv)
  args, pargs = split_args(argv)
  pos = positional(args)
  die("usage: spinel-race minimize prog.rb FILE [--mode=race|fuzz]") if pos.size < 2
  mode = opt(args, "mode", "fuzz")
  minimize(pos[0], pos[1], mode, pargs, opt(args, "jobs", ncpu.to_s).to_i, opt(args, "max-runs", "300").to_i,
           opt(args, "timeout", "60"))
end

# ---- traces: the steps of a schedule in Ruby terms ----

class Step
  attr_accessor :tid, :kind, :site, :addr
  def initialize(tid, kind, site, addr)
    @tid = tid
    @kind = kind
    @site = site
    @addr = addr
  end
end

def read_lines(path)
  File.exist?(path) ? File.read(path).split("\n") : []
end

# Runs the schedule with the trace engine; answers the steps, the sites and the thread names.
def trace_of(rb, file, pargs, timeout, policy)
  bin = program_bin(rb, false)
  dir = mktmp
  tr = "#{dir}/run.trace"
  pol = file == "" ? policy : "replay:@#{file}"
  run_bin(bin, pargs, ["SPINEL_SCHED=#{pol}", "SPINEL_RACE_ENGINES=trace", "SPINEL_RACE_TRACE=#{tr}"], timeout, dir, "run")
  ok, dump = capture("#{q(HOME + "/build/predict")} --dump #{q(tr)}")
  steps = []
  dump.each_line do |l|
    w = l.split
    next if w.size < 4
    steps.push(Step.new(w[0].to_i, w[1], w[2].to_i, w[3]))
  end
  sites = read_lines(tr + ".sites")
  names = {}
  read_lines(tr + ".threads").each do |l|
    i = l.index(" ")
    names[l[0, i].to_i] = l[i + 1..] if i
  end
  rm_rf(dir)
  [steps, sites, names]
end

def site_name(sites, s)
  s >= 0 && s < sites.size ? sites[s] : "(runtime)"
end

# "Thread.new at a.rb:3 [2]": two threads made at one place have one name
def thread_label(names, tid)
  "#{names[tid] || "thread"} [#{tid}]"
end

def step_text(st, sites, names)
  return "#{st.kind}s #{thread_label(names, st.addr.to_i(16))}" if st.kind == "fork" || st.kind == "join"
  "#{st.kind} #{site_name(sites, st.site)}"
end

# the scheduler's own handoffs, not the program's
def internal?(st, sites)
  (st.kind == "signal" || st.kind == "wait") && (st.site < 0 || st.site >= sites.size)
end

def describe_switches(rb, file, pargs, timeout)
  steps, sites, names = trace_of(rb, file, pargs, timeout, "")
  prev = -1
  last = nil
  shown = 0
  steps.each do |st|
    next unless st.kind == "read" || st.kind == "write" || st.kind == "acquire" || st.kind == "release"
    if prev >= 0 && st.tid != prev && last
      puts "  after the #{last.kind} at #{site_name(sites, last.site)}, switched to #{thread_label(names, st.tid)}"
      shown += 1
    end
    prev = st.tid
    last = st
  end
  puts "  (no switch between two threads' accesses)" if shown == 0
end

def cmd_show(argv)
  args, pargs = split_args(argv)
  pos = positional(args)
  die("usage: spinel-race show prog.rb FILE [--html=OUT]") if pos.size < 2
  all_steps, sites, names = trace_of(pos[0], pos[1], pargs, opt(args, "timeout", "60"), "")
  steps = all_steps.reject { |st| internal?(st, sites) }
  tids = steps.map(&:tid).uniq.sort
  html = opt(args, "html", "")
  if html != ""
    s = "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"><title>#{File.basename(pos[1])}</title>\n" \
        "<style>body{font:13px ui-monospace,monospace}td,th{padding:2px 10px;border-bottom:1px solid #ddd;" \
        "vertical-align:top}th{position:sticky;top:0;background:#fff}</style></head><body>\n" \
        "<p>#{pos[0]}, schedule #{pos[1]}</p>\n<table><tr><th>#</th>"
    tids.each { |t| s += "<th>#{thread_label(names, t)}</th>" }
    s += "</tr>\n"
    steps.each_with_index do |st, i|
      s += "<tr><td>#{i}</td>"
      tids.each { |t| s += t == st.tid ? "<td>#{step_text(st, sites, names)}</td>" : "<td></td>" }
      s += "</tr>\n"
    end
    File.write(html, s + "</table></body></html>\n")
    puts "spinel-race show: #{html}"
    return
  end
  w = 0
  tids.each { |t| w = thread_label(names, t).size if thread_label(names, t).size > w }
  steps.each { |st| w = step_text(st, sites, names).size if step_text(st, sites, names).size > w }
  w += 2
  head = ""
  tids.each { |t| head += thread_label(names, t).ljust(w) }
  puts head.rstrip
  steps.each do |st|
    line = ""
    tids.each { |t| line += (t == st.tid ? step_text(st, sites, names) : "").ljust(w) }
    puts line.rstrip
  end
end

# ---- confirming (DESIGN.md §5.4.3) ----

def outcome(r)
  ex = ""
  r.err.each_line { |l| ex = l.chomp if l =~ /\(\w+(::\w+)*\)$/ }
  s = "exit #{r.status}"
  s += ", #{ex}" if ex != ""
  s
end

def cmd_confirm(argv)
  args, pargs = split_args(argv)
  pos = positional(args)
  die("usage: spinel-race confirm prog.rb --pair=A,B | --atom=R,W[,O] | --deadlock=A1>B1,A2>B2") if pos.empty?
  rb = pos[0]
  timeout = opt(args, "timeout", "30")
  bin = program_bin(rb, false)
  dir = mktmp
  pair = opt(args, "pair", "")
  atom = opt(args, "atom", "")
  dl = opt(args, "deadlock", "")
  confirmed = false
  if pair != ""
    res = {}
    ["ab", "ba"].each do |o|
      r = run_bin(bin, pargs, ["SPINEL_SCHED=race:#{pair}:#{o}", "SPINEL_RACE_FAIL_ON=none"], timeout, dir, o)
      reached = r.err.include?("spinel-race steer: race at ")
      confirmed ||= reached
      first = o == "ab" ? pair.split(",")[0] : pair.split(",")[1]
      puts "#{first} first: #{reached ? "race reached" : "race not reached"}; #{outcome(r)}"
      res[o] = r
    end
    a = res["ab"]
    b = res["ba"]
    if a.status != b.status || a.out != b.out
      puts "the two orders end differently:"
      puts "  exit #{a.status} / #{b.status}" if a.status != b.status
      puts "  the output differs" if a.out != b.out
    else
      puts "the two orders end the same"
    end
  elsif atom != ""
    r = run_bin(bin, pargs, ["SPINEL_SCHED=atom:#{atom}", "SPINEL_RACE_FAIL_ON=none"], timeout, dir, "atom")
    confirmed = r.err.include?("atomicity violation, confirmed")
    puts confirmed ? "atomicity violation confirmed: another thread's write came in between; #{outcome(r)}" : "not confirmed in this run"
  elsif dl != ""
    r = run_bin(bin, pargs, ["SPINEL_SCHED=deadlock:#{dl}", "SPINEL_RACE_FAIL_ON=none"], timeout, dir, "dl")
    confirmed = r.err.include?("spinel-race: deadlock\n") || r.err.include?("deadlock detected") || r.timeout
    puts confirmed ? "deadlock confirmed: #{r.timeout ? "the run hung" : outcome(r)}" : "not confirmed in this run"
  else
    die("confirm needs --pair, --atom or --deadlock")
  end
  rm_rf(dir)
  exit(confirmed ? RACE_STATUS : 0)
end

# ---- prediction (E3) ----

def cmd_predict(argv)
  args, pargs = split_args(argv)
  pos = positional(args)
  die("usage: spinel-race predict prog.rb [--schedule=FILE] [--confirm] | predict TRACE") if pos.empty?
  tr = pos[0]
  rb = ""
  dir = ""
  if tr.end_with?(".rb")
    rb = tr
    bin = program_bin(rb, false)
    mkdir_p("#{WORK}/traces")
    dir = mktmp
    tr = "#{WORK}/traces/#{File.basename(rb, ".rb")}.trace"
    sched = opt(args, "schedule", "")
    pol = sched == "" ? opt(args, "policy", "random:1") : "replay:@#{sched}"
    run_bin(bin, pargs, ["SPINEL_SCHED=#{pol}", "SPINEL_RACE_ENGINES=trace", "SPINEL_RACE_TRACE=#{tr}"],
            opt(args, "timeout", "60"), dir, "run")
  end
  die("no trace #{tr}") unless File.exist?(tr)
  sites = read_lines(tr + ".sites")
  ok, out = capture("#{q(HOME + "/build/predict")}#{flag(args, "all") ? " --all" : ""} #{q(tr)}")
  die("the predictor failed: #{out}") unless ok
  n = 0
  confirmed = 0
  out.each_line do |l|
    w = l.split
    next if w.size < 3
    a = site_name(sites, w[1].to_i)
    b = site_name(sites, w[2].to_i)
    n += 1
    line = "spinel-race: #{w[0]} race between #{a} and #{b}"
    if flag(args, "confirm") && rb != ""
      bin = program_bin(rb, false)
      hit = false
      ["ab", "ba"].each do |o|
        r = run_bin(bin, pargs, ["SPINEL_SCHED=race:#{a},#{b}:#{o}", "SPINEL_RACE_FAIL_ON=none"], "30", dir, "c")
        hit ||= r.err.include?("spinel-race steer: race at ")
      end
      confirmed += 1 if hit
      line += hit ? ", confirmed" : ", not confirmed"
    end
    puts line
  end
  puts "spinel-race predict: #{n} race#{n == 1 ? "" : "s"} from #{tr}" + (flag(args, "confirm") ? ", #{confirmed} confirmed" : "")
  rm_rf(dir) if dir != ""
  exit(confirmed > 0 ? RACE_STATUS : 0)
end

# ---- reports: text and SARIF (DESIGN.md §5.5.4) ----

def jstr(s)
  return "null" if s.nil?
  o = "\""
  s.to_s.each_char do |c|
    o += case c
         when "\"" then "\\\""
         when "\\" then "\\\\"
         when "\n" then "\\n"
         when "\t" then "\\t"
         else c
         end
  end
  o + "\""
end

def place_text(p)
  p.nil? ? "(runtime code)" : "#{p["file"]}:#{p["line"]}"
end

def sarif_location(p, msg)
  return "" if p.nil?
  "{\"physicalLocation\":{\"artifactLocation\":{\"uri\":#{jstr(p["file"].to_s)}},\"region\":{\"startLine\":#{p["line"].to_i}}}" +
    (msg == "" ? "" : ",\"message\":{\"text\":#{jstr(msg)}}") + "}"
end

def thread_text(t)
  return "a thread" if t.nil?
  n = t["name"]
  d = t["display"].to_s
  n.nil? ? d : "\"#{n}\" (#{d})"
end

def report_lines(path)
  seen = {}
  out = []
  File.read(path).each_line do |l|
    next if l.strip == ""
    j = JSON.parse(l)
    k = j["stable_fingerprint"].to_s
    next if seen.key?(k)
    seen[k] = true
    out.push(j)
  end
  out
end

def cmd_report(argv)
  args, _ = split_args(argv)
  pos = positional(args)
  die("usage: spinel-race report [--format=text|sarif] IN.jsonl [-o OUT]") if pos.empty?
  fmt = opt(args, "format", "text")
  i = args.index("-o")
  out = i ? args[i + 1] : ""
  reps = []
  pos.each { |p| reps.concat(report_lines(p)) unless out != "" && p == out }
  s = ""
  if fmt == "sarif"
    rules = {}
    results = []
    reps.each do |j|
      kind = j["kind"].to_s
      rules[kind] = true
      acc = j["accesses"]
      a0 = acc.size > 0 ? acc[0] : nil
      title = kind.tr("-", " ")
      title += " on #{j["object"]["slot"]}" unless j["object"]["slot"].nil?
      msg = title
      acc.each_with_index { |a, k| msg += "#{k == 0 ? ": " : "; "}#{a["op"]} at #{place_text(a["site"])} by #{thread_text(a["thread"])}" }
      rel = []
      acc.each_with_index { |a, k| rel.push(sarif_location(a["site"], "#{a["op"]} by #{thread_text(a["thread"])}")) if k > 0 && !a["site"].nil? }
      al = j["object"]["allocated_at"]
      rel.push(sarif_location(al, "allocated here")) unless al.nil?
      flows = acc.map do |a|
        fr = a["frames"].map { |f| "{\"location\":" + sarif_location(f["def"], f["method"].nil? ? "in the method defined here" : "in #{f["method"]}") + "}" }
        fr.push("{\"location\":" + sarif_location(a["site"], "#{a["op"]} by #{thread_text(a["thread"])}") + "}") unless a["site"].nil?
        "{\"locations\":[" + fr.reject { |x| x.include?("\"location\":}") }.join(",") + "]}"
      end
      r = "{\"ruleId\":#{jstr("spinel-race/" + kind)},\"level\":#{jstr(j["confirmed"] == true || kind == "data-race" ? "error" : "warning")}," \
          "\"message\":{\"text\":#{jstr(msg)}}"
      r += ",\"locations\":[" + sarif_location(a0["site"], "") + "]" if !a0.nil? && !a0["site"].nil?
      r += ",\"relatedLocations\":[" + rel.each_with_index.map { |x, k| x.sub("{\"physicalLocation\"", "{\"id\":#{k},\"physicalLocation\"") }.join(",") + "]" unless rel.empty?
      r += ",\"codeFlows\":[{\"threadFlows\":[" + flows.join(",") + "]}]"
      r += ",\"partialFingerprints\":{\"spinelRace/v1\":#{jstr(j["stable_fingerprint"].to_s)}}}"
      results.push(r)
    end
    rl = rules.keys.map do |k|
      "{\"id\":#{jstr("spinel-race/" + k)},\"name\":#{jstr(k)},\"shortDescription\":{\"text\":#{jstr(k.tr("-", " ") + " between Ruby threads")}}}"
    end
    s = "{\"version\":\"2.1.0\",\"$schema\":\"https://json.schemastore.org/sarif-2.1.0.json\",\"runs\":[{\"tool\":{\"driver\":" \
        "{\"name\":\"spinel-race\",\"informationUri\":\"https://github.com/ydah/spinel-race\",\"rules\":[" + rl.join(",") + "]}}," \
        "\"results\":[" + results.join(",") + "]}]}\n"
  else
    reps.each do |j|
      title = j["kind"].to_s.tr("-", " ")
      title += " on #{j["object"]["slot"]}" unless j["object"]["slot"].nil?
      title += " of #{j["object"]["class"]}" unless j["object"]["class"].nil?
      title += ", confirmed" if j["confirmed"] == true && j["kind"] != "data-race"
      s += "spinel-race: #{title}\n"
      j["accesses"].each do |a|
        s += "  #{a["op"]} at #{place_text(a["site"])} by #{thread_text(a["thread"])}\n"
        a["frames"].each { |f| s += "    in #{f["method"].nil? ? "the method defined at" : f["method"]} #{place_text(f["def"])}\n" }
      end
      s += "  hint: #{j["hint"]}\n" unless j["hint"].nil?
      sc = j["schedule"]
      s += "  schedule: #{sc["file"]}\n" if !sc.nil? && !sc["file"].nil?
    end
  end
  if out == ""
    print s
  else
    File.write(out, s)
    puts "spinel-race report: #{reps.size} report#{reps.size == 1 ? "" : "s"} in #{out}"
  end
end

# ---- the bounded search (DESIGN.md §5.4.3, ROADMAP P4.3) ----

class Decision
  attr_accessor :kind, :n, :chosen, :ids, :ops, :addrs
  def initialize
    @kind = ""
    @n = 0
    @chosen = 0
    @ids = []
    @ops = []
    @addrs = []
  end
end

def parse_explore_log(path)
  out = []
  read_lines(path).each do |l|
    w = l.split
    next if w.empty?
    d = Decision.new
    d.kind = w[0]
    if w[0] == "y" && w.size >= 6
      d.n = 2
      d.ids = [w[1].to_i]
      d.ops = [w[2].to_i]
      d.addrs = [w[3]]
      d.chosen = w[5].to_i
    elsif w[0] == "p" && w.size >= 3
      d.n = w[1].to_i
      d.chosen = w[2].to_i
      k = 3
      while k + 3 < w.size + 1 && k + 1 < w.size
        d.ids.push(w[k].to_i)
        d.ops.push(w[k + 1].to_i)
        d.addrs.push(w[k + 2])
        k += 4
      end
    end
    out.push(d)
  end
  out
end

# SR_OP_*: 0 none, 1 unknown, 2 read, 3 write, 4.. sync
def independent(op1, a1, op2, a2)
  return false if op1 == 1 || op2 == 1
  return true if op1 == 0 || op2 == 0
  return true if a1 != a2
  sync1 = op1 >= 4
  sync2 = op2 >= 4
  return false if sync1 || sync2
  op1 == 2 && op2 == 2
end

class Node
  attr_accessor :prefix, :sleep_ids, :sleep_ops, :sleep_addrs
  def initialize(prefix)
    @prefix = prefix
    @sleep_ids = []
    @sleep_ops = []
    @sleep_addrs = []
  end
end

def cmd_explore(argv)
  args, pargs = split_args(argv)
  pos = positional(args)
  die("usage: spinel-race explore prog.rb [--bound=K] [--max-runs=N] [--mode=race|fuzz]") if pos.empty?
  rb = pos[0]
  bound = opt(args, "bound", "2").to_i
  max_runs = opt(args, "max-runs", "1000").to_i
  mode = opt(args, "mode", "fuzz")
  timeout = opt(args, "timeout", "60")
  expect = opt(args, "expect", "0").to_i
  bin = program_bin(rb, mode == "race")
  dir = mktmp
  mkdir_p("#{WORK}/schedules")
  stack = [Node.new("")]
  runs = 0
  pruned = 0
  fails = 0
  first_fail = ""
  t0 = Time.now.to_f
  until stack.empty? || runs >= max_runs
    node = stack.pop
    plan = "#{dir}/plan.sched"
    File.write(plan, sched_encode(node.prefix, "explore", ""))
    log = "#{dir}/plan.log"
    sched = "#{dir}/run.sched"
    r = run_bin(bin, pargs, ["SPINEL_SCHED=explore:@#{plan}", "SPINEL_RACE_EXPLORE_LOG=#{log}", "SPINEL_SCHED_LOG=#{sched}",
                             "SPINEL_RACE_DIR=#{WORK}"], timeout, dir, "run")
    runs += 1
    key = failure_key(r, expect)
    if key != ""
      fails += 1
      if first_fail == ""
        first_fail = "#{WORK}/schedules/#{File.basename(rb, ".rb")}-explore.sched"
        system("cp #{q(sched)} #{q(first_fail)}")
        stamp_schedule(first_fail, rb)
        puts "FAIL #{short(key)}"
        puts "     schedule: #{first_fail}"
      end
      break unless flag(args, "all")
    end
    ds = parse_explore_log(log)
    taken = ""
    ds.each { |d| taken += d.chosen.to_s(36)[0] }
    pre = 0
    node.prefix.size.times { |i| pre += 1 if i < ds.size && ds[i].kind == "y" && node.prefix[i] == "1" }
    s_ids = node.sleep_ids.dup
    s_ops = node.sleep_ops.dup
    s_addrs = node.sleep_addrs.dup
    kids = []
    (node.prefix.size...ds.size).each do |j|
      d = ds[j]
      if d.kind == "y"
        if d.chosen == 0 && pre < bound
          kids.push(Node.new(taken[0, j] + "1"))
        end
        pre += 1 if d.chosen == 1
      else
        explored_ids = [d.ids[d.chosen] || -1]
        explored_ops = [d.ops[d.chosen] || 1]
        explored_addrs = [d.addrs[d.chosen] || ""]
        (0...d.n).each do |k|
          next if k == d.chosen || k >= d.ids.size || k > 61
          if s_ids.include?(d.ids[k])
            pruned += 1
            next
          end
          kid = Node.new(taken[0, j] + k.to_s(36))
          kid.prefix = taken[0, j] + "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"[k]
          s_ids.each_index do |m|
            next unless independent(s_ops[m], s_addrs[m], d.ops[k], d.addrs[k])
            kid.sleep_ids.push(s_ids[m])
            kid.sleep_ops.push(s_ops[m])
            kid.sleep_addrs.push(s_addrs[m])
          end
          explored_ids.each_index do |m|
            next unless independent(explored_ops[m], explored_addrs[m], d.ops[k], d.addrs[k])
            kid.sleep_ids.push(explored_ids[m])
            kid.sleep_ops.push(explored_ops[m])
            kid.sleep_addrs.push(explored_addrs[m])
          end
          kids.push(kid)
          explored_ids.push(d.ids[k])
          explored_ops.push(d.ops[k])
          explored_addrs.push(d.addrs[k])
        end
      end
      # the operation this decision ran wakes the sleepers it conflicts with
      ran_id = -1
      ran_op = 1
      ran_addr = ""
      if d.kind == "y" && d.chosen == 0
        ran_id = d.ids[0]
        ran_op = d.ops[0]
        ran_addr = d.addrs[0]
      elsif d.kind == "p" && d.chosen < d.ids.size
        ran_id = d.ids[d.chosen]
        ran_op = d.ops[d.chosen]
        ran_addr = d.addrs[d.chosen]
      end
      next if ran_id < 0
      keep_i = []
      keep_o = []
      keep_a = []
      s_ids.each_index do |m|
        next if s_ids[m] == ran_id || !independent(s_ops[m], s_addrs[m], ran_op, ran_addr)
        keep_i.push(s_ids[m])
        keep_o.push(s_ops[m])
        keep_a.push(s_addrs[m])
      end
      s_ids = keep_i
      s_ops = keep_o
      s_addrs = keep_a
    end
    kids.each { |k| stack.push(k) }
  end
  rm_rf(dir)
  dt = Time.now.to_f - t0
  why = stack.empty? ? "all of them" : runs >= max_runs ? "stopped at --max-runs" : "stopped at the first failure"
  puts "spinel-race explore: #{runs} schedules of #{rb} with at most #{bound} preemption#{bound == 1 ? "" : "s"} in #{format("%.1f", dt)} s, " \
       "#{why} (#{pruned} left out as equivalent); #{fails} failed"
  exit(fails > 0 ? 1 : 0)
end

# ---- coverage (ROADMAP P3.4) ----

def cmd_coverage(argv)
  args, pargs = split_args(argv)
  pos = positional(args)
  die("usage: spinel-race coverage prog.rb [--schedules=N] [--policy=P]") if pos.empty?
  rb = pos[0]
  n = opt(args, "schedules", "20").to_i
  policy = opt(args, "policy", "random")
  bin = program_bin(rb, false)
  dir = mktmp
  pairs = {}
  growth = []
  (1..n).each do |s|
    cov = "#{dir}/cov"
    run_bin(bin, pargs, ["SPINEL_SCHED=#{with_seed(policy, s)}", "SPINEL_RACE_COVERAGE=#{cov}"], opt(args, "timeout", "60"), dir, "run")
    read_lines(cov).each { |l| pairs[l] = true if l != "" }
    growth.push(pairs.size)
  end
  rm_rf(dir)
  puts "spinel-race coverage: #{pairs.size} reads-from pair#{pairs.size == 1 ? "" : "s"} of #{rb} over #{n} schedules (#{policy})"
  puts "  after 1, #{n / 4 > 0 ? n / 4 : 1}, #{n / 2 > 0 ? n / 2 : 1}, #{n}: #{growth[0]}, #{growth[(n / 4 > 0 ? n / 4 : 1) - 1]}, #{growth[(n / 2 > 0 ? n / 2 : 1) - 1]}, #{growth[n - 1]}"
  pairs.keys.sort.each { |k| puts "  #{k.split.join(" -> ")}" } if flag(args, "list")
end

# ---- main ----

argv = ARGV.dup
die("usage: spinel-race COMMAND ... (build, run, hunt, replay, minimize, confirm, report, predict, explore, show, coverage)") if argv.empty?
cmd = argv[0]
if cmd == "--run"
  cmd_run(argv[1..], true)
elsif cmd == "--no-tsan" && argv[1] == "--run"
  cmd_run(argv[2..], false)
elsif cmd.end_with?(".rb") || (cmd == "--no-tsan" && argv.size > 1)
  # the old form: prog.rb [-o OUT]
  a = argv.dup
  tsan = true
  if a[0] == "--no-tsan"
    tsan = false
    a.shift
  end
  out = File.basename(a[0], ".rb")
  out = a[2] if a[1] == "-o" && a[2]
  build(a[0], out, tsan)
else
  rest = argv[1..]
  case cmd
  when "build" then cmd_build(rest)
  when "run" then cmd_run(rest.reject { |x| x == "--no-tsan" }, !rest.include?("--no-tsan"))
  when "hunt" then cmd_hunt(rest)
  when "replay" then cmd_replay(rest)
  when "minimize" then cmd_minimize(rest)
  when "confirm" then cmd_confirm(rest)
  when "report" then cmd_report(rest)
  when "predict" then cmd_predict(rest)
  when "explore" then cmd_explore(rest)
  when "show" then cmd_show(rest)
  when "coverage" then cmd_coverage(rest)
  else die("no command #{cmd}")
  end
end
