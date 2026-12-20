# kind: race
# a global ||= lazy initialization runs twice.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

$builds = 0
def make
  $builds += 1
  [1, 2, 3]
end
THREADS.times.map { Thread.new { noise; $conf ||= make } }.each(&:join)
raise "built #{$builds} times" if $builds != 1
