#pragma once

#include <QDialog>

/// Built-in user guide, opened from Help → DarnToc Help (H or F1). Port of the Mac HelpView.
class HelpWindow : public QDialog
{
    Q_OBJECT
public:
    explicit HelpWindow(QWidget *parent = nullptr);
    /// Shows the single help window, creating it the first time.
    static void showHelp(QWidget *parent);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
};
