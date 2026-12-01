%% Pixel convergence against the analytic solution: rectangular shuttlecock
% Evaluates vat.loads.PixelForceTorqueCalculator (MSAA 8) on the rectangular
% shuttlecock at several num_pixel over a pitch sweep and compares each result
% with the exact Sentman load of rect_shuttlecock_analytical.m. The shuttlecock
% has only flat faces, so every mesh level from make_rect_shuttlecock.m is the
% exact geometry and the remaining error comes from the raster alone.
%
% Errors (as in verify_rect_shuttlecock_analytical.m):
%   e_F = |F - F_exact| / |F_exact|             per angle
%   e_M = |M - M_exact| / max_theta |M_exact|   (the torque is ~0 at 0 deg pitch)
%
% Timing: every resolution gets a fresh calculator and one untimed warm-up
% evaluation (OpenGL context, shader compilation, buffer allocation), so the
% runtime is only the pitch sweep itself, reported per evaluation.
%
% Figures: error over num_pixel, runtime over pixel count (num_pixel^2) and
% error over runtime.
%
% Requires ADBSat on the MATLAB path (for environment()) and the Aerospace
% Toolbox.

clear; close all;
vat.setLogLevel("error");

assert(exist('environment', 'file') == 2, 'ADBSat is not on the MATLAB path; run ADBSat_dynpath first.');
assert(exist('atmosnrlmsise00', 'file') == 2, 'atmosnrlmsise00 (Aerospace Toolbox) is required.');

%% Inputs
num_pixels = [100, 200, 400, 800, 1200, 1600, 2200, 3200]; % raster edge lengths, each 2x the previous
num_msaa_samples = 8;
pitch__deg = -44:0.1:44;  % ADBSat angles of attack [deg], |pitch| < 45
mesh_level = 0;         % any level is exact (flat faces); the coarsest is the cheapest

param_eq = environment(struct(), 300e3, 0, 0, 1, 0, 140, 140, ones([1, 7]) * 15, 1);
param_eq.gsi_model = 'sentman';
param_eq.alpha = 1;
param_eq.Tw = 300;
vat_setup = adbsat_to_vat(param_eq, 'coeff_sentman');

folder = fileparts(mfilename('fullpath'));
mesh = dir(fullfile(folder, 'rect_shuttlecock', sprintf('rect_shuttlecock_L%d_*tri.obj', mesh_level)));
assert(isscalar(mesh), 'Expected one L%d mesh in rect_shuttlecock/; run make_rect_shuttlecock.m first.', ...
       mesh_level);
geometry = vat.geometry.RotatableMeshGeometry(fullfile(mesh.folder, mesh.name));

%% Flow per angle, identical to ADBSat's calc_coeff
num_angles = numel(pitch__deg);
L_gb = [1 0 0; 0 -1 0; 0 0 -1]; % body to geometric (mesh)
v_rel__m_per_s = zeros(num_angles, 3);
for a = 1:num_angles
    aoa = deg2rad(pitch__deg(a));
    L_wb = [cos(aoa), 0, sin(aoa); 0, 1, 0; -sin(aoa), 0, cos(aoa)]; % body to wind, sideslip 0
    v_rel__m_per_s(a, :) = -vat_setup.speed__m_per_s * (L_gb * L_wb' * [-1; 0; 0])';
end

%% Exact solution
force_exact__N = zeros(num_angles, 3);
torque_exact__Nm = zeros(num_angles, 3);
for a = 1:num_angles
    [force_exact__N(a, :), torque_exact__Nm(a, :)] = rect_shuttlecock_analytical(pitch__deg(a), param_eq);
end

%% Evaluate every resolution
num_res = numel(num_pixels);
force__N = zeros(num_angles, 3, num_res);
torque__Nm = zeros(num_angles, 3, num_res);
runtime__s = zeros(num_res, 1); % mean wall time per evaluation, warm-up excluded
for k = 1:num_res
    calculator = vat.loads.PixelForceTorqueCalculator(geometry, vat_setup.gsi_model, num_pixels(k), ...
                                                      NumMsaaSamples = num_msaa_samples);
    calculator.calc_aero_load(v_rel__m_per_s(1, :), vat_setup.T_wall__K, vat_setup.aero_cond); % warm-up

    timer = tic;
    for a = 1:num_angles
        [force__N(a, :, k), torque__Nm(a, :, k)] = calculator.calc_aero_load(v_rel__m_per_s(a, :), ...
                                                                             vat_setup.T_wall__K, ...
                                                                             vat_setup.aero_cond);
    end
    runtime__s(k) = toc(timer) / num_angles;
    clear calculator;
end

%% Errors against the exact solution
error_force = reshape(vecnorm(force__N - force_exact__N, 2, 2) ./ vecnorm(force_exact__N, 2, 2), ...
                      num_angles, num_res);
error_torque = reshape(vecnorm(torque__Nm - torque_exact__Nm, 2, 2) ./ max(vecnorm(torque_exact__Nm, 2, 2)), ...
                       num_angles, num_res);
rms_force = sqrt(mean(error_force.^2, 1))';
max_force = max(error_force, [], 1)';
rms_torque = sqrt(mean(error_torque.^2, 1))';
max_torque = max(error_torque, [], 1)';
order_force = [NaN; log2(rms_force(1:end - 1) ./ rms_force(2:end))];
order_torque = [NaN; log2(rms_torque(1:end - 1) ./ rms_torque(2:end))];

fprintf('Pixel convergence against the analytic solution, Sentman, pitch %g..%g deg (%d angles), MSAA %d, %s\n', ...
        pitch__deg(1), pitch__deg(end), num_angles, num_msaa_samples, mesh.name);
fprintf('%9s | %10s %10s %7s | %10s %10s %7s | %12s\n', 'num_pixel', 'RMS e_F %', 'max e_F %', 'order', ...
        'RMS e_M %', 'max e_M %', 'order', 'ms per eval');
for k = 1:num_res
    fprintf('%9d | %10.4f %10.4f %7.2f | %10.4f %10.4f %7.2f | %12.3f\n', num_pixels(k), ...
            100 * rms_force(k), 100 * max_force(k), order_force(k), ...
            100 * rms_torque(k), 100 * max_torque(k), order_torque(k), 1e3 * runtime__s(k));
end

colors = lines(2);
plot_title = sprintf('Rectangular shuttlecock, pixel calculator, MSAA %d, pitch %g..%g deg', ...
                     num_msaa_samples, pitch__deg(1), pitch__deg(end));

%% Figure 1: error over num_pixel
figure('Name', 'Error over num_pixel', 'Position', [100 100 800 550]);
plot_errors(num_pixels, rms_force, max_force, rms_torque, max_torque, colors);
xticks(num_pixels);
xlabel('num\_pixel (raster edge length)');
ylabel('|F - F_{exact}| / |F_{exact}|,   |M - M_{exact}| / max |M_{exact}|');
title(plot_title);
legend('Location', 'southwest');

%% Figure 2: runtime over pixel count
figure('Name', 'Runtime over pixel count', 'Position', [140 140 800 550]);
runtime_bars = bar(1e3 * runtime__s, 'FaceColor', colors(1, :));
set(gca, 'YScale', 'log'); % runtimes span orders of magnitude
text(runtime_bars.XEndPoints, runtime_bars.YEndPoints, compose('%.2f', runtime_bars.YData), ...
     'HorizontalAlignment', 'center', 'VerticalAlignment', 'bottom', 'FontSize', 8);
grid on;
xticklabels(compose('%d^2', num_pixels));
xlabel('Pixel count (num\_pixel^2)');
ylabel('Runtime per evaluation [ms]');
title(sprintf('%s, warm-up excluded', plot_title));

%% Figure 3: error over runtime
figure('Name', 'Error over runtime', 'Position', [180 180 800 550]);
plot_errors(1e3 * runtime__s, rms_force, max_force, rms_torque, max_torque, colors);
text(1e3 * runtime__s, rms_force, compose('  %d px', num_pixels), 'FontSize', 8, ...
     'VerticalAlignment', 'bottom');
xlabel('Runtime per evaluation [ms]');
ylabel('|F - F_{exact}| / |F_{exact}|,   |M - M_{exact}| / max |M_{exact}|');
title(plot_title);
legend('Location', 'southwest');

%% Export the figures as TikZ/pgfplots
% Written straight from the data arrays into the shared adbsat/tikz folder: one
% tikzpicture per file, to be \input into a document whose preamble has
%   \usepackage{pgfplots} \pgfplotsset{compat=1.18}
tikz_folder = fullfile(fileparts(folder), 'tikz');
if ~isfolder(tikz_folder)
    mkdir(tikz_folder);
end
tex_title = sprintf('Rectangular shuttlecock, MSAA %d, pitch $%g\\ldots%g^\\circ$', ...
                    num_msaa_samples, pitch__deg(1), pitch__deg(end));
error_label = '  ylabel={Relative error vs.\ analytic [\%]},';
error_plots = @(x) [tikz_plot('color=blue, thick, mark=o', x, 100 * rms_force, 'force, RMS'), ...
                    tikz_plot('color=blue, dashed, mark=o', x, 100 * max_force, 'force, max'), ...
                    tikz_plot('color=red, thick, mark=square', x, 100 * rms_torque, 'torque, RMS'), ...
                    tikz_plot('color=red, dashed, mark=square', x, 100 * max_torque, 'torque, max')];

% Figure 1: error over num_pixel
lines_tex = [tikz_header(), ...
             {'\begin{semilogxaxis}[', ...
              '  width=0.8\textwidth, height=0.55\textwidth, grid=both,', ...
              ['  xtick={' strjoin(compose('%d', num_pixels), ',') '}, log ticks with fixed point,'], ...
              '  xticklabel style={rotate=45, anchor=north east, font=\small},', ...
              '  xlabel={num\_pixel (raster edge length)}, ymin=0,', ...
              error_label, ...
              ['  title={' tex_title '},'], ...
              '  legend pos=north east, legend cell align=left]'}, ...
             error_plots(num_pixels), ...
             {'\end{semilogxaxis}', '\end{tikzpicture}'}];
writelines(lines_tex, fullfile(tikz_folder, 'rect_shuttlecock_pixel_error.tex'));

% Figure 2: runtime bars over pixel count, log y with the value on each bar
lines_tex = [tikz_header(), ...
             {'\begin{axis}[', ...
              '  ybar, ymode=log, log origin=infty, bar width=12pt,', ...
              '  width=0.8\textwidth, height=0.55\textwidth, ymajorgrids,', ...
              sprintf('  xtick={%s}, xticklabels={%s}, enlarge x limits=0.08,', ...
                      strjoin(compose('%d', 1:num_res), ','), strjoin(compose('$%d^2$', num_pixels), ',')), ...
              '  nodes near coords, point meta=rawy,', ...
              '  nodes near coords style={font=\tiny, /pgf/number format/fixed, /pgf/number format/precision=2},', ...
              '  xlabel={Pixel count (num\_pixel$^2$)}, ylabel={Runtime per evaluation [ms]},', ...
              ['  title={' tex_title ', warm-up excluded}]']}, ...
             tikz_plot('fill=blue!60', 1:num_res, 1e3 * runtime__s, '', false), ...
             {'\end{axis}', '\end{tikzpicture}'}];
writelines(lines_tex, fullfile(tikz_folder, 'rect_shuttlecock_pixel_runtime.tex'));

% Figure 3: error over runtime, each point labelled with its num_pixel
point_labels = arrayfun(@(k) sprintf('\\node[font=\\tiny, anchor=south west] at (axis cs:%.6g,%.6g) {%d px};', ...
                                     1e3 * runtime__s(k), 100 * rms_force(k), num_pixels(k)), ...
                        1:num_res, 'UniformOutput', false);
lines_tex = [tikz_header(), ...
             {'\begin{semilogxaxis}[', ...
              '  width=0.8\textwidth, height=0.55\textwidth, grid=both,', ...
              '  xlabel={Runtime per evaluation [ms]}, ymin=0,', ...
              error_label, ...
              ['  title={' tex_title '},'], ...
              '  legend pos=north east, legend cell align=left]'}, ...
             error_plots(1e3 * runtime__s), point_labels, ...
             {'\end{semilogxaxis}', '\end{tikzpicture}'}];
writelines(lines_tex, fullfile(tikz_folder, 'rect_shuttlecock_pixel_error_runtime.tex'));
fprintf('\nTikZ figures written to %s\n', tikz_folder);

%% Local functions
function lines_tex = tikz_header()
    lines_tex = {sprintf('%% Generated by verify_rect_shuttlecock_pixel_convergence.m on %s', ...
                         char(datetime('now', 'Format', 'yyyy-MM-dd HH:mm'))), ...
                 '% Preamble: \usepackage{pgfplots} \pgfplotsset{compat=1.18}', ...
                 '\begin{tikzpicture}'};
end

function lines_tex = tikz_plot(style, x, y, legend_entry, with_legend)
    % One \addplot with inline coordinates; the legend entry only if requested.
    if nargin < 5
        with_legend = true;
    end
    points = compose('(%.6g,%.6g)', [x(:), y(:)]);
    lines_tex = {sprintf('\\addplot[%s] coordinates {%s};', style, strjoin(points', ' '))};
    if with_legend
        lines_tex{end + 1} = sprintf('\\addlegendentry{%s}', legend_entry);
    end
end

function plot_errors(x, rms_force, max_force, rms_torque, max_torque, colors)
    % RMS and max error of force and torque over x on log-log axes.
    semilogx(x, rms_force, 'o-', 'Color', colors(1, :), 'LineWidth', 1.5, 'DisplayName', 'force, RMS');
    hold on;
    semilogx(x, max_force, 'o--', 'Color', colors(1, :), 'DisplayName', 'force, max');
    semilogx(x, rms_torque, 's-', 'Color', colors(2, :), 'LineWidth', 1.5, 'DisplayName', 'torque, RMS');
    semilogx(x, max_torque, 's--', 'Color', colors(2, :), 'DisplayName', 'torque, max');
    grid on;
end
