%% Verification against the analytic solution: rectangular shuttlecock, pitch sweep
% Compares the vat pixel calculator and ADBSat with the exact Sentman load of
% rect_shuttlecock_analytical.m (derivation in rect_shuttlecock_analytical.md)
% on every mesh level written by make_rect_shuttlecock.m.
%
%   1. Sanity check, shading off: analytic vs vat (per-triangle sum of its
%      Sentman model) and ADBSat (shadow flag 0) on the coarsest mesh. Both
%      must agree to ~1e-6, which confirms geometry, frames and GSI mapping.
%   2. Pitch sweep with shading: errors of vat and ADBSat against the exact
%      solution per mesh level (force normalised per angle, torque by the
%      largest exact torque over the sweep), a convergence plot and the
%      sweep curves.
%   3. Runtime per mesh, as in verify_shuttlecock_pitch_sweep.m: vat setup and
%      sweep (after one untimed warm-up) against ADBSat import and sweep.
%
% Requires ADBSat on the MATLAB path (run ADBSat_dynpath) and the Aerospace
% Toolbox. ADBSat runs on every mesh in every run; its intermediate files go
% to a fresh temporary folder that is deleted afterwards.

clear; close all;
vat.setLogLevel("warn");

assert(exist('ADBSatFcn', 'file') == 2 && exist('environment', 'file') == 2, ...
       'ADBSat is not on the MATLAB path; run ADBSat_dynpath first.');
assert(exist('atmosnrlmsise00', 'file') == 2, 'atmosnrlmsise00 (Aerospace Toolbox) is required.');

%% Inputs
pitch__deg = -44:1:44;  % ADBSat angles of attack [deg], |pitch| < 45
num_pixel = 2000;       % vat raster resolution
num_msaa_samples = 8;   % vat MSAA samples

param_eq = environment(struct(), 300e3, 0, 0, 1, 0, 140, 140, ones([1, 7]) * 15, 1);
param_eq.gsi_model = 'sentman';
param_eq.alpha = 1;
param_eq.Tw = 300;
vat_setup = adbsat_to_vat(param_eq, 'coeff_sentman');
q__Pa = vat_setup.dynamic_pressure__Pa;

folder = fileparts(mfilename('fullpath'));
files = dir(fullfile(folder, 'rect_shuttlecock', 'rect_shuttlecock_L*.obj'));
assert(~isempty(files), 'No meshes in rect_shuttlecock/; run make_rect_shuttlecock.m first.');
levels = cellfun(@(name) str2double(regexp(name, '_L(\d+)_', 'tokens', 'once')), {files.name});
[levels, order] = sort(levels);
files = files(order);
num_meshes = numel(files);

% ADBSat reads and writes .mat files; give this run its own folder
work_folder = tempname;
mkdir(work_folder);

%% Flow per angle, identical to ADBSat's calc_coeff
num_angles = numel(pitch__deg);
L_gb = [1 0 0; 0 -1 0; 0 0 -1];
L_gw = zeros(3, 3, num_angles);
v_rel__m_per_s = zeros(num_angles, 3);
for a = 1:num_angles
    aoa = deg2rad(pitch__deg(a));
    L_wb = [cos(aoa), 0, sin(aoa); 0, 1, 0; -sin(aoa), 0, cos(aoa)]; % body to wind, sideslip 0
    L_gw(:, :, a) = L_gb * L_wb';
    v_rel__m_per_s(a, :) = -vat_setup.speed__m_per_s * (L_gw(:, :, a) * [-1; 0; 0])';
end

%% Exact solution
force_exact__N = zeros(num_angles, 3);
torque_exact__Nm = zeros(num_angles, 3);
force_exact_unshaded__N = zeros(num_angles, 3);
for a = 1:num_angles
    [force_exact__N(a, :), torque_exact__Nm(a, :)] = rect_shuttlecock_analytical(pitch__deg(a), param_eq);
    force_exact_unshaded__N(a, :) = rect_shuttlecock_analytical(pitch__deg(a), param_eq, Shading = false);
end

%% 1. Sanity check without shading on the coarsest mesh
coarse_file = fullfile(files(1).folder, files(1).name);
coarse_mat = ADBSatImport(coarse_file, work_folder, 0);
meshdata = load(coarse_mat, 'meshdata').meshdata;
unshaded = load(ADBSatFcn(coarse_mat, fullfile(work_folder, 'unshaded'), param_eq, pitch__deg, 0, ...
                          0, 0, 0, 1, 0), 'aedb').aedb;
error_unshaded_vat = 0;
error_unshaded_adb = 0;
for a = 1:num_angles
    force_vat_sum__N = zeros(1, 3);
    for i = 1:numel(meshdata.Areas)
        force_vat_sum__N = force_vat_sum__N + reshape(vat_setup.gsi_model.calc_aero_force_torque( ...
            meshdata.Areas(i), meshdata.SurfN(:, i)', meshdata.BariC(:, i)', v_rel__m_per_s(a, :), ...
            vat_setup.T_wall__K, vat_setup.aero_cond), 1, 3);
    end
    force_adb__N = q__Pa * unshaded.AreaRef * (L_gw(:, :, a) * ...
        [unshaded.aero.Cf_wX(a, 1); unshaded.aero.Cf_wY(a, 1); unshaded.aero.Cf_wZ(a, 1)])';
    reference = norm(force_exact_unshaded__N(a, :));
    error_unshaded_vat = max(error_unshaded_vat, norm(force_vat_sum__N - force_exact_unshaded__N(a, :)) / reference);
    error_unshaded_adb = max(error_unshaded_adb, norm(force_adb__N - force_exact_unshaded__N(a, :)) / reference);
end
fprintf('Sanity check without shading (%s): max |dF|/|F| vat %.2e, ADBSat %.2e\n\n', ...
        files(1).name, error_unshaded_vat, error_unshaded_adb);

%% vat warm-up: the first OpenGL context and driver start-up must not count against one mesh
warmup_geometry = vat.geometry.RotatableMeshGeometry(coarse_file);
warmup_calculator = vat.loads.PixelForceTorqueCalculator(warmup_geometry, vat_setup.gsi_model, num_pixel, ...
                                                         NumMsaaSamples = num_msaa_samples);
warmup_calculator.calc_aero_load(v_rel__m_per_s(1, :), vat_setup.T_wall__K, vat_setup.aero_cond);
clear warmup_calculator warmup_geometry;

%% 2. vat and ADBSat on every mesh, with shading
num_triangles = zeros(num_meshes, 1);
runtime__s = nan(num_meshes, 1);
vat_setup_time__s = zeros(num_meshes, 1);
vat_sweep_time__s = zeros(num_meshes, 1);
force_vat__N = zeros(num_angles, 3, num_meshes);
torque_vat__Nm = zeros(num_angles, 3, num_meshes);
force_adb__N = zeros(num_angles, 3, num_meshes);
torque_adb__Nm = zeros(num_angles, 3, num_meshes);
for k = 1:num_meshes
    mesh_file = fullfile(files(k).folder, files(k).name);
    [~, mesh_name] = fileparts(mesh_file);

    % vat: setup (geometry load, upload, shaders) and sweep timed separately
    timer = tic;
    geometry = vat.geometry.RotatableMeshGeometry(mesh_file);
    calculator = vat.loads.PixelForceTorqueCalculator(geometry, vat_setup.gsi_model, num_pixel, ...
                                                      NumMsaaSamples = num_msaa_samples);
    vat_setup_time__s(k) = toc(timer);
    timer = tic;
    for a = 1:num_angles
        [force_vat__N(a, :, k), torque_vat__Nm(a, :, k)] = calculator.calc_aero_load( ...
            v_rel__m_per_s(a, :), vat_setup.T_wall__K, vat_setup.aero_cond);
    end
    vat_sweep_time__s(k) = toc(timer);
    quality = geometry.get_mesh_quality();
    num_triangles(k) = quality.num_triangles;
    clear calculator geometry;

    fprintf('ADBSat: %s ...\n', mesh_name);
    timer = tic;
    mat_file = ADBSatImport(mesh_file, work_folder, 0);
    result_file = ADBSatFcn(mat_file, fullfile(work_folder, mesh_name), param_eq, pitch__deg, 0, ...
                            1, 0, 0, 1, 0);
    runtime__s(k) = toc(timer);
    aedb = load(result_file, 'aedb').aedb;
    for a = 1:num_angles
        Cf_w = [aedb.aero.Cf_wX(a, 1); aedb.aero.Cf_wY(a, 1); aedb.aero.Cf_wZ(a, 1)];
        Cm_B = [aedb.aero.Cm_BX(a, 1); aedb.aero.Cm_BY(a, 1); aedb.aero.Cm_BZ(a, 1)];
        force_adb__N(a, :, k) = q__Pa * aedb.AreaRef * (L_gw(:, :, a) * Cf_w);
        torque_adb__Nm(a, :, k) = q__Pa * aedb.AreaRef * aedb.LenRef * (L_gb * Cm_B);
    end
end
rmdir(work_folder, 's');
vat_total_time__s = vat_setup_time__s + vat_sweep_time__s;
speedup = runtime__s ./ vat_total_time__s;

%% Errors against the exact solution
[error_force_vat, error_torque_vat] = relative_errors(force_vat__N, torque_vat__Nm, force_exact__N, torque_exact__Nm);
[error_force_adb, error_torque_adb] = relative_errors(force_adb__N, torque_adb__Nm, force_exact__N, torque_exact__Nm);
rms = @(x) sqrt(mean(x.^2, 1))';
peak = @(x) max(x, [], 1)';

fprintf('Sentman, pitch %g..%g deg (%d angles); vat pixel %d px, MSAA %d\n', pitch__deg(1), pitch__deg(end), ...
        num_angles, num_pixel, num_msaa_samples);
fprintf('Errors against the analytic solution [%%]\n');
fprintf('%5s %9s | %9s %9s %9s %9s | %9s %9s %9s %9s\n', 'level', 'triangles', 'ADB rmsF', 'ADB maxF', ...
        'ADB rmsM', 'ADB maxM', 'vat rmsF', 'vat maxF', 'vat rmsM', 'vat maxM');
table_rows = 100 * [rms(error_force_adb), peak(error_force_adb), rms(error_torque_adb), peak(error_torque_adb), ...
                    rms(error_force_vat), peak(error_force_vat), rms(error_torque_vat), peak(error_torque_vat)];
for k = 1:num_meshes
    fprintf('%5s %9d | %9.4f %9.4f %9.4f %9.4f | %9.4f %9.4f %9.4f %9.4f\n', sprintf('L%d', levels(k)), ...
            num_triangles(k), table_rows(k, :));
end
fprintf('\nRuntime for the whole sweep [s]\n');
fprintf('%5s %9s | %10s %10s %10s | %10s | %9s\n', 'level', 'triangles', 'vat setup', 'vat sweep', ...
        'vat total', 'ADBSat', 'ADB / vat');
for k = 1:num_meshes
    fprintf('%5s %9d | %10.2f %10.2f %10.2f | %10.1f | %9.0f\n', sprintf('L%d', levels(k)), num_triangles(k), ...
            vat_setup_time__s(k), vat_sweep_time__s(k), vat_total_time__s(k), runtime__s(k), speedup(k));
end

%% Figure 1: convergence against the exact solution
colors = lines(4);
figure('Name', 'Convergence to the analytic solution', 'Position', [100 100 850 560]);
loglog(num_triangles, rms(error_force_adb), 'o-', 'Color', colors(1, :), 'LineWidth', 1.5, ...
       'DisplayName', 'ADBSat force, RMS');
hold on;
loglog(num_triangles, peak(error_force_adb), 'o--', 'Color', colors(1, :), 'DisplayName', 'ADBSat force, max');
loglog(num_triangles, rms(error_torque_adb), 's-', 'Color', colors(2, :), 'LineWidth', 1.5, ...
       'DisplayName', 'ADBSat torque, RMS');
loglog(num_triangles, peak(error_torque_adb), 's--', 'Color', colors(2, :), 'DisplayName', 'ADBSat torque, max');
loglog(num_triangles, rms(error_force_vat), 'd-', 'Color', colors(3, :), 'LineWidth', 1.5, ...
       'DisplayName', 'vat force, RMS');
loglog(num_triangles, peak(error_force_vat), 'd--', 'Color', colors(3, :), 'DisplayName', 'vat force, max');
loglog(num_triangles, rms(error_torque_vat), '^-', 'Color', colors(4, :), 'LineWidth', 1.5, ...
       'DisplayName', 'vat torque, RMS');
loglog(num_triangles, peak(error_torque_vat), '^--', 'Color', colors(4, :), 'DisplayName', 'vat torque, max');
guide = rms(error_force_adb);
grid on;
xlabel('Triangle count');
ylabel('|F - F_{exact}| / |F_{exact}|,   |M - M_{exact}| / max |M_{exact}|');
title(sprintf('Rectangular shuttlecock, Sentman, pitch %g..%g deg', pitch__deg(1), pitch__deg(end)));
legend('Location', 'southwest');

%% Figure 2: sweep curves
figure('Name', 'Pitch sweep against the analytic solution', 'Position', [120 120 1300 420]);
layout = tiledlayout(1, 3, 'TileSpacing', 'compact');
title(layout, 'Analytic (black), ADBSat levels (light = coarse, dark = fine), vat on the finest mesh (dashed)');
mesh_colors = flipud(parula(num_meshes + 2));
mesh_colors = mesh_colors(2:end - 1, :);
quantities = {force_adb__N, force_vat__N, force_exact__N, 1, 'F_x [N]'; ...
              force_adb__N, force_vat__N, force_exact__N, 3, 'F_z [N]'; ...
              torque_adb__Nm, torque_vat__Nm, torque_exact__Nm, 2, 'M_y [Nm]'};
alpha_star__deg = atand(0.2 / (0.2 + 0.3 * sqrt(2)));
for p = 1:size(quantities, 1)
    [adb, vat_values, exact, component, label] = quantities{p, :};
    nexttile;
    hold on;
    for k = 1:num_meshes
        plot(pitch__deg, adb(:, component, k), '-', 'Color', mesh_colors(k, :), ...
             'DisplayName', sprintf('ADBSat L%d (%d tri)', levels(k), num_triangles(k)));
    end
    plot(pitch__deg, vat_values(:, component, end), '--', 'Color', colors(3, :), 'LineWidth', 1.5, ...
         'DisplayName', sprintf('vat L%d', levels(end)));
    plot(pitch__deg, exact(:, component), 'k-', 'LineWidth', 2, 'DisplayName', 'analytic');
    xline([-alpha_star__deg, alpha_star__deg], ':', 'HandleVisibility', 'off');
    grid on;
    xlabel('Pitch [deg]');
    ylabel(label);
    if p == 1
        legend('Location', 'best', 'FontSize', 7);
    end
end

%% Figure 3: runtime comparison
mesh_labels = arrayfun(@(k) sprintf('%d tri', num_triangles(k)), 1:num_meshes, 'UniformOutput', false);
mesh_categories = reordercats(categorical(mesh_labels), mesh_labels);
figure('Name', 'Runtime', 'Position', [160 160 1000 500]);
bars = bar(mesh_categories, [vat_total_time__s, runtime__s], 'grouped');
bars(1).DisplayName = sprintf('vat pixel (%d px, MSAA %d, GPU)', num_pixel, num_msaa_samples);
bars(2).DisplayName = 'ADBSat (CPU, MATLAB)';
ylim([min([vat_total_time__s; runtime__s]) / 2, max(runtime__s) * 1.1]);
grid on;
ylabel('Runtime for the whole sweep [s]');
title(sprintf('Runtime for %d angles (vat: setup + sweep after warm-up; ADBSat: import + sweep)', num_angles));
legend('Location', 'northwest');

%% Export the figures as TikZ/pgfplots
% Written straight from the data arrays into the shared adbsat/tikz folder: one
% tikzpicture per file, to be \input into a document whose preamble has
%   \usepackage{pgfplots} \usepgfplotslibrary{groupplots} \usetikzlibrary{calc} \pgfplotsset{compat=1.18}
tikz_folder = fullfile(fileparts(folder), 'tikz');
if ~isfolder(tikz_folder)
    mkdir(tikz_folder);
end
sweep_title = sprintf('Rectangular shuttlecock, Sentman, pitch $%g\\ldots%g^\\circ$', pitch__deg(1), pitch__deg(end));

% Figure 1: convergence
lines_tex = [tikz_header(), ...
             {'\begin{loglogaxis}[', ...
              '  width=0.8\textwidth, height=0.55\textwidth, grid=both,', ...
              '  xlabel={Triangle count},', ...
              '  ylabel={Relative error vs.\ analytic [\%]},', ...
              ['  title={' sweep_title '},'], ...
              '  legend pos=outer north east, legend cell align=left]'}, ...
             tikz_plot('color=blue, thick, mark=o', num_triangles, 100 * rms(error_force_adb), 'ADBSat force, RMS'), ...
             tikz_plot('color=blue, dashed, mark=o', num_triangles, 100 * peak(error_force_adb), 'ADBSat force, max'), ...
             tikz_plot('color=red, thick, mark=square', num_triangles, 100 * rms(error_torque_adb), ...
                       'ADBSat torque, RMS'), ...
             tikz_plot('color=red, dashed, mark=square', num_triangles, 100 * peak(error_torque_adb), ...
                       'ADBSat torque, max'), ...
             tikz_plot('color=teal, thick, mark=diamond', num_triangles, 100 * rms(error_force_vat), 'vat force, RMS'), ...
             tikz_plot('color=teal, dashed, mark=diamond', num_triangles, 100 * peak(error_force_vat), 'vat force, max'), ...
             tikz_plot('color=orange, thick, mark=triangle', num_triangles, 100 * rms(error_torque_vat), ...
                       'vat torque, RMS'), ...
             tikz_plot('color=orange, dashed, mark=triangle', num_triangles, 100 * peak(error_torque_vat), ...
                       'vat torque, max'), ...
             {'\end{loglogaxis}', '\end{tikzpicture}'}];
writelines(lines_tex, fullfile(tikz_folder, 'rect_shuttlecock_convergence.tex'));

% Figure 2: sweep curves, one groupplot with three panels
lines_tex = tikz_header();
for k = 1:num_meshes
    lines_tex{end + 1} = sprintf('\\definecolor{mesh%d}{rgb}{%.4f,%.4f,%.4f}', k, mesh_colors(k, :)); %#ok<SAGROW>
end
lines_tex{end + 1} = sprintf('\\definecolor{vatcolor}{rgb}{%.4f,%.4f,%.4f}', colors(3, :));
lines_tex = [lines_tex, ...
             {'\begin{groupplot}[', ...
              '  group style={group size=3 by 1, horizontal sep=1.6cm},', ...
              '  width=0.31\textwidth, height=0.3\textwidth, grid=major,', ...
              '  xlabel={Pitch [$^\circ$]}, legend style={font=\tiny}, legend cell align=left]'}];
axis_labels = {'$F_x$ [N]', '$F_z$ [N]', '$M_y$ [N\,m]'};
for p = 1:size(quantities, 1)
    [adb, vat_values, exact, component] = quantities{p, 1:4};
    lines_tex{end + 1} = sprintf('\\nextgroupplot[ylabel={%s}%s]', axis_labels{p}, ...
                                 repmat(', legend to name=rectsweeplegend', 1, p == 1)); %#ok<SAGROW>
    for k = 1:num_meshes
        lines_tex = [lines_tex, tikz_plot(sprintf('color=mesh%d', k), pitch__deg, adb(:, component, k), ...
                                          sprintf('ADBSat L%d (%d tri)', levels(k), num_triangles(k)), ...
                                          p == 1)]; %#ok<AGROW>
    end
    lines_tex = [lines_tex, ...
                 tikz_plot('color=vatcolor, thick, dashed', pitch__deg, vat_values(:, component, end), ...
                           sprintf('vat L%d', levels(end)), p == 1), ...
                 tikz_plot('color=black, very thick', pitch__deg, exact(:, component), 'analytic', p == 1)]; %#ok<AGROW>
    for alpha_line__deg = [-alpha_star__deg, alpha_star__deg]
        lines_tex{end + 1} = sprintf(['\\draw[densely dotted] ({rel axis cs:0,0} -| {axis cs:%.6g,0}) -- ' ...
                                      '({rel axis cs:0,1} -| {axis cs:%.6g,0});'], ...
                                     alpha_line__deg, alpha_line__deg); %#ok<SAGROW>
    end
end
lines_tex = [lines_tex, {'\end{groupplot}', ...
                         '\node[anchor=north] at ($(group c2r1.south)+(0,-1.2cm)$) {\pgfplotslegendfromname{rectsweeplegend}};', ...
                         '\end{tikzpicture}'}];
writelines(lines_tex, fullfile(tikz_folder, 'rect_shuttlecock_curves.tex'));

% Figure 3: runtime bars
level_names = compose('L%d', levels(:)');
lines_tex = [tikz_header(), ...
             {'\begin{axis}[', ...
              '  ybar, bar width=6pt, width=0.8\textwidth, height=0.5\textwidth,', ...
              ['  symbolic x coords={' strjoin(level_names, ',') '}, xtick=data,'], ...
              ['  xticklabels={' strjoin(compose('%d', num_triangles(:)'), ',') '},'], ...
              '  enlarge x limits=0.08, ymin=0, enlarge y limits={upper, value=0.25},', ...
              '  xlabel={Triangle count}, ylabel={Runtime for the whole sweep [s]}, ymajorgrids,', ...
              sprintf('  title={Runtime for %d angles}, legend pos=north west, legend cell align=left]', ...
                      num_angles)}, ...
             tikz_bars('fill=blue!60', level_names, vat_total_time__s, ...
                       sprintf('vat pixel (%d px, MSAA %d, GPU)', num_pixel, num_msaa_samples)), ...
             tikz_bars('fill=orange!80', level_names, runtime__s, 'ADBSat (CPU, MATLAB)'), ...
             {'\end{axis}', '\end{tikzpicture}'}];
writelines(lines_tex, fullfile(tikz_folder, 'rect_shuttlecock_runtime.tex'));
fprintf('\nTikZ figures written to %s\n', tikz_folder);

%% Local functions
function lines_tex = tikz_header()
    lines_tex = {sprintf('%% Generated by verify_rect_shuttlecock_analytical.m on %s', ...
                         char(datetime('now', 'Format', 'yyyy-MM-dd HH:mm'))), ...
                 '% Preamble: \usepackage{pgfplots} \usepgfplotslibrary{groupplots} \usetikzlibrary{calc} \pgfplotsset{compat=1.18}', ...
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

function lines_tex = tikz_bars(style, categories, values, legend_entry)
    points = cellfun(@(c, v) sprintf('(%s,%.6g)', c, v), categories(:), num2cell(values(:)), ...
                     'UniformOutput', false);
    lines_tex = {sprintf('\\addplot[%s] coordinates {%s};', style, strjoin(points', ' ')), ...
                 sprintf('\\addlegendentry{%s}', legend_entry)};
end

function [error_force, error_torque] = relative_errors(force__N, torque__Nm, force_ref__N, torque_ref__Nm)
    % Force normalised per angle, torque by its largest reference magnitude over the sweep.
    error_force = reshape(vecnorm(force__N - force_ref__N, 2, 2) ./ vecnorm(force_ref__N, 2, 2), ...
                          size(force__N, 1), []);
    error_torque = reshape(vecnorm(torque__Nm - torque_ref__Nm, 2, 2) ./ max(vecnorm(torque_ref__Nm, 2, 2)), ...
                           size(torque__Nm, 1), []);
end
