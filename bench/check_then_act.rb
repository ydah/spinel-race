# A check-then-act race: two threads find @mode unset and both build it.
# Prints how many times it was built (1 when the threads do not overlap).
class Config
  def initialize
    @mode = nil
    @builds = 0
  end

  def mode
    @mode ||= build
  end

  def build
    @builds += 1
    "fast"
  end

  def builds
    @builds
  end
end

cfg = Config.new
ts = 2.times.map { Thread.new { cfg.mode } }
ts.each(&:join)
puts cfg.builds
