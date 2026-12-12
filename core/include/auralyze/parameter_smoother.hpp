#pragma once

#include <cmath>
#include <cstddef>
#include <type_traits>

namespace auralyze
{

/**
 * @brief Real-time safe linear parameter smoother.
 *
 * Advances a parameter linearly over a fixed sample count computed from
 * sample rate and ramp duration. All methods are noexcept with zero allocations.
 */
template <typename T = double>
requires std::is_floating_point_v<T>
class LinearSmoother
{
public:
    LinearSmoother() noexcept = default;

    void reset(double sample_rate, double ramp_time_sec) noexcept
    {
        const double clamped_time = (ramp_time_sec > 0.0) ? ramp_time_sec : 0.0;
        if (sample_rate > 0.0 && clamped_time > 0.0)
        {
            const long long rounded = std::llround(sample_rate * clamped_time);
            total_steps_ = (rounded > 0) ? static_cast<std::size_t>(rounded) : 0;
        }
        else
        {
            total_steps_ = 0;
        }

        current_ = target_;
        step_ = T{0};
        remaining_steps_ = 0;
    }

    void set_current_and_target(T value) noexcept
    {
        current_ = value;
        target_ = value;
        step_ = T{0};
        remaining_steps_ = 0;
    }

    void set_target(T target) noexcept
    {
        if (target == target_ && remaining_steps_ == 0)
        {
            return;
        }

        target_ = target;
        if (total_steps_ == 0 || current_ == target_)
        {
            current_ = target_;
            step_ = T{0};
            remaining_steps_ = 0;
            return;
        }

        remaining_steps_ = total_steps_;
        step_ = (target_ - current_) / static_cast<T>(total_steps_);
    }

    [[nodiscard]] T next() noexcept
    {
        if (remaining_steps_ == 0)
        {
            return current_;
        }

        --remaining_steps_;
        if (remaining_steps_ == 0)
        {
            current_ = target_;
            step_ = T{0};
        }
        else
        {
            current_ += step_;
        }
        return current_;
    }

    void skip(std::size_t num_samples) noexcept
    {
        if (num_samples == 0 || remaining_steps_ == 0)
        {
            return;
        }

        if (num_samples >= remaining_steps_)
        {
            current_ = target_;
            step_ = T{0};
            remaining_steps_ = 0;
            return;
        }

        remaining_steps_ -= num_samples;
        current_ += step_ * static_cast<T>(num_samples);
    }

    [[nodiscard]] T current() const noexcept
    {
        return current_;
    }

    [[nodiscard]] T target() const noexcept
    {
        return target_;
    }

    [[nodiscard]] bool is_smoothing() const noexcept
    {
        return remaining_steps_ > 0;
    }

private:
    T current_{T{0}};
    T target_{T{0}};
    T step_{T{0}};
    std::size_t total_steps_{0};
    std::size_t remaining_steps_{0};
};

/**
 * @brief Real-time safe one-pole exponential parameter smoother.
 *
 * Implements y[n] = y[n-1] + alpha * (target - y[n-1]) where
 * alpha = 1 - exp(-1 / (tau * sample_rate)), snapping cleanly to target
 * within snap_epsilon to eliminate denormal tails.
 */
template <typename T = double>
requires std::is_floating_point_v<T>
class ExponentialSmoother
{
public:
    ExponentialSmoother() noexcept = default;

    void reset(double sample_rate, double time_constant_sec, T snap_epsilon = T{1e-6}) noexcept
    {
        snap_epsilon_ = (snap_epsilon >= T{0}) ? snap_epsilon : T{0};

        if (sample_rate > 0.0 && time_constant_sec > 0.0)
        {
            const double alpha_d = 1.0 - std::exp(-1.0 / (time_constant_sec * sample_rate));
            alpha_ = static_cast<T>(alpha_d);
        }
        else
        {
            alpha_ = T{1};
        }

        current_ = target_;
        is_smoothing_ = false;
    }

    void set_current_and_target(T value) noexcept
    {
        current_ = value;
        target_ = value;
        is_smoothing_ = false;
    }

    void set_target(T target) noexcept
    {
        target_ = target;
        if (alpha_ >= T{1} || std::abs(target_ - current_) <= snap_epsilon_)
        {
            current_ = target_;
            is_smoothing_ = false;
            return;
        }

        is_smoothing_ = true;
    }

    [[nodiscard]] T next() noexcept
    {
        if (!is_smoothing_)
        {
            return current_;
        }

        current_ += alpha_ * (target_ - current_);
        if (std::abs(target_ - current_) <= snap_epsilon_)
        {
            current_ = target_;
            is_smoothing_ = false;
        }
        return current_;
    }

    void skip(std::size_t num_samples) noexcept
    {
        if (!is_smoothing_ || num_samples == 0)
        {
            return;
        }

        if (alpha_ >= T{1})
        {
            current_ = target_;
            is_smoothing_ = false;
            return;
        }

        const double decay = std::pow(1.0 - static_cast<double>(alpha_), static_cast<double>(num_samples));
        current_ = target_ - static_cast<T>(decay * static_cast<double>(target_ - current_));
        if (std::abs(target_ - current_) <= snap_epsilon_)
        {
            current_ = target_;
            is_smoothing_ = false;
        }
    }

    [[nodiscard]] T current() const noexcept
    {
        return current_;
    }

    [[nodiscard]] T target() const noexcept
    {
        return target_;
    }

    [[nodiscard]] bool is_smoothing() const noexcept
    {
        return is_smoothing_;
    }

private:
    T current_{T{0}};
    T target_{T{0}};
    T alpha_{T{1}};
    T snap_epsilon_{T{1e-6}};
    bool is_smoothing_{false};
};

} // namespace auralyze
