#include <QApplication>

int runTestDomain(int argc, char **argv);
int runTestApplication(int argc, char **argv);
int runTestInfrastructure(int argc, char **argv);
int runTestGui(int argc, char **argv);

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    int status = 0;
    status |= runTestDomain(argc, argv);
    status |= runTestApplication(argc, argv);
    status |= runTestInfrastructure(argc, argv);
    status |= runTestGui(argc, argv);
    return status;
}
